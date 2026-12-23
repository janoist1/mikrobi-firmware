#ifndef MIKROBI_AUDIO_DRIVER_PLAYBACK_HPP
#define MIKROBI_AUDIO_DRIVER_PLAYBACK_HPP

#include "mikrobi/audio/driver/ring.hpp"

#include <optional>

namespace mikrobi::audio::driver {

struct PlaybackCounts {
    std::uint64_t underruns; // Times that an open stream ran dry.
    std::uint64_t silence;   // Frames of silence inside open streams.
    std::uint64_t late;      // Copies or purges that the DMA overtook.
    std::uint64_t missed;    // Descriptors without a notice.
    std::uint64_t shorted;   // Transfers with the wrong size.
    std::uint64_t failed;    // Notices without a known buffer.
};

// The result of one write.
struct Played {
    hal::Status status;     // ok, cancelled or io_error.
    std::uint32_t rendered; // Frames that the DMA has sent. Always all of them with ok.
};

// The speaker side. One task owns it. The DMA never stops: it sends silence where nothing was
// written. Positions count frames on the DMA, which is some milliseconds ahead of the loudspeaker.
class Playback {
  public:
    // Takes all notices.
    void update(Notices &notices) noexcept;

    // Places up to one block behind the last one, or as early as possible if that is over. Copies
    // the samples, to both slots. busy: no room yet.
    template <typename Clock>
    hal::Status write(Clock clock, const std::int16_t *pcm, std::uint32_t frames) noexcept {
        const auto status = place(clock(), pcm, frames);
        return status == hal::Status::ok ? settle(clock()) : status;
    }
    // Results in the order of the writes. Take them all, or writes become busy.
    std::optional<Played> take() noexcept;

    // No more writes follow in this stream, so running dry is no underrun any more.
    void seal() noexcept;
    // Drops everything that the DMA does not have yet. Silence follows after at most 12 ms.
    // The writes that it cuts end with `result`.
    template <typename Clock>
    void cancel(Clock clock, hal::Status result = hal::Status::cancelled) noexcept {
        const auto cut = drop(clock(), result);
        if (cut && begun(*cut / block_frames, clock())) {
            ++counts_.late;
        }
    }
    // The transfer stands still or cannot be trusted. Ends all writes and clears the whole ring,
    // because the DMA may still run.
    void fail() noexcept;
    void restart() noexcept;

    bool ready() const noexcept { return ring_.ready(); }
    // Sealed or cancelled, and everything is sent and taken.
    bool idle() const noexcept { return !open_ && used_ == 0 && written_ <= sent(); }
    // Frames sent since the start, with silence. Grows only when the DMA moves.
    std::uint64_t sent() const noexcept { return ring_.completed() * block_frames; }
    // Frames written and not sent yet.
    std::uint64_t queued() const noexcept { return written_ > sent() ? written_ - sent() : 0; }
    const PlaybackCounts &counts() const noexcept { return counts_; }

  private:
    struct Write {
        std::uint64_t first;
        std::uint32_t frames; // Those that will be sent.
        hal::Status status;
    };

    std::uint64_t starts(std::uint64_t block) const noexcept;
    // Whether the DMA may have read from this block.
    bool begun(std::uint64_t block, hal::MonotonicTime now) const noexcept;
    std::uint64_t earliest(hal::MonotonicTime now) const noexcept;
    // Calls `edit` with the DMA samples of each block in the range, and their count of frames.
    template <typename Edit>
    void each_part(std::uint64_t from, std::uint64_t to, Edit edit) noexcept {
        while (from < to) {
            const auto offset = static_cast<std::uint32_t>(from % block_frames);
            const auto count = static_cast<std::uint32_t>(
                to - from < block_frames - offset ? to - from : block_frames - offset);
            edit(ring_.buffer(from / block_frames) + offset * frame_slots, count);
            from += count;
        }
    }
    void silence(std::uint64_t from, std::uint64_t to) noexcept;
    hal::Status place(hal::MonotonicTime now, const std::int16_t *pcm,
                      std::uint32_t frames) noexcept;
    hal::Status settle(hal::MonotonicTime now) noexcept;
    std::optional<std::uint64_t> drop(hal::MonotonicTime now, hal::Status result) noexcept;
    void end_gap(std::uint64_t at) noexcept;
    Write &write_at(unsigned index) noexcept { return writes_[(head_ + index) % writes_.size()]; }

    Ring ring_{};
    std::array<Write, 8> writes_{};
    unsigned head_{};
    unsigned used_{};
    std::uint64_t written_{}; // End of the last write.
    bool open_{};
    bool dry_{};
    PlaybackCounts counts_{};
};

} // namespace mikrobi::audio::driver

#endif
