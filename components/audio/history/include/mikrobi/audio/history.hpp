#ifndef MIKROBI_AUDIO_HISTORY_HPP
#define MIKROBI_AUDIO_HISTORY_HPP

#include <array>
#include <cstddef>
#include <cstdint>

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/types.hpp"

namespace mikrobi::audio {

using SpeechBlock = std::array<std::int16_t, 160>;

enum class CaptureStatus { ok, wait, busy, stale, invalid, retry_capture };

struct Opening {
    CaptureStatus status = CaptureStatus::invalid;
    hal::SamplePosition first{};
    std::uint16_t pre_samples{};
};

struct Read {
    CaptureStatus status = CaptureStatus::invalid;
    hal::SamplePosition first{};
    std::size_t count{};
};

// One serialized owner per capture clock. Fence foreign capture callbacks before entry.
// Use increasing nonzero local generations for injected wakes and playback episodes,
// including cues. Only a successful opening signals visual feedback. No audio cue.
class History {
  public:
    static constexpr std::size_t reach = 8000;       // An opening goes back at most 500 ms.
    static constexpr std::size_t live_limit = 32000; // The writer may be 2 s behind the opening.
    using Ring = std::array<std::int16_t, reach + live_limit>;
    static_assert(sizeof(Ring) == 80000);

    explicit History(hal::SampleDuration acoustic_tail) noexcept : tail_(acoustic_tail) {}
    History(const History &) = delete;
    History &operator=(const History &) = delete;

    // Borrow one FW-012 speech tick on its 16 kHz output clock. Advance through
    // missing ticks. A jump or explicit break starts a new eligible span and
    // invalidates any open cursor. Reject stale or malformed ticks without effects.
    hal::Status push(hal::SamplePosition first, const SpeechBlock &speech,
                     bool discontinuity) noexcept;

    // Mark before sound starts. Until matching real drain (even after cancellation)
    // all samples are suspect. Map the exclusive TX end onto the capture clock,
    // accounting for conversion delay. Late drain can reveal an already captured suffix.
    hal::Status playback(hal::Generation id) noexcept;
    hal::Status drain(hal::Generation id, hal::SamplePosition end) noexcept;

    // For the drains from here on.
    void set_tail(hal::SampleDuration acoustic_tail) noexcept { tail_ = acoustic_tail; }

    // Inject at open with the exact required first sample saved at wake/button time.
    // Resume reuses the playback generation and starts exactly at drain + tail.
    // Wait until that boundary. Never shorten a lost prefix. Success snapshots
    // [first, next) once for listen_open. Retry retires the attempt.
    Opening wake(hal::Generation id, hal::SamplePosition first) noexcept;
    Opening resume(hal::Generation id) noexcept;

    // Reserve downstream space first. Copy and consume up to one tick, prefix then
    // live. Only [0, count) is written. A stalled reader losing even one unread
    // sample or exceeding live_limit gets retry_capture until fenced.
    Read read(hal::Generation id, SpeechBlock &out) noexcept;

    // Close or cancel through this generation synchronously. Discard old eligibility
    // but keep the contamination barrier. Older or repeated fences have no effect.
    void fence(hal::Generation through) noexcept;

  private:
    enum class State { idle, resumable, reading, lost };

    void check() const noexcept {
        MIKROBI_INVARIANT(oldest_ <= next_ && next_ - oldest_ <= ring_.size());
        MIKROBI_INVARIANT(playing_ == 0 || playing_ <= generation_);
        MIKROBI_INVARIANT(state_ == State::idle || generation_ != 0);
        if (state_ == State::reading) {
            MIKROBI_INVARIANT(playing_ == 0 && cursor_ >= oldest_ && cursor_ >= clean_);
            MIKROBI_INVARIANT(cursor_ <= next_ && prefix_end_ <= next_);
        }
    }

    Opening open(std::uint64_t first) noexcept;

    Ring ring_{};
    hal::SampleDuration tail_;
    std::uint64_t next_{};
    std::uint64_t oldest_{}; // Contiguous retained span, before applying contamination.
    std::uint64_t clean_{};  // First position outside the latest acoustic tail.
    std::uint64_t generation_{};
    std::uint64_t playing_{};
    std::uint64_t playback_start_{};
    std::uint64_t cursor_{};
    std::uint64_t prefix_end_{};
    State state_{};
};

} // namespace mikrobi::audio

#endif
