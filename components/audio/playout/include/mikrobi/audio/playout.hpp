#ifndef MIKROBI_AUDIO_PLAYOUT_HPP
#define MIKROBI_AUDIO_PLAYOUT_HPP

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/audio_playback.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/opus/codec.hpp"
#include "mikrobi/wire/streams.hpp"

#include <array>
#include <cstdint>
#include <optional>

namespace mikrobi::audio {

// Local generation is unique across reconnects, including when wire IDs restart.
struct PlaybackStream {
    hal::Generation generation{};
    wire::Count id{};
};

struct Report {
    PlaybackStream stream;
    wire::Playout counts;
};

// Composition reserves seven consecutive 10 ms slots in the port's pool.
// Only access free slots. Seal after the final submission to flush any device
// tail. Counters are cumulative for the port. All calls are bounded and nonblocking.
struct PlaybackPool {
    virtual ~PlaybackPool() = default;
    virtual std::array<std::int16_t, 240> &samples(hal::BufferHandle handle) noexcept = 0;
    virtual void seal() noexcept = 0;
    // True only after the port has consumed or purged all output, including
    // underrun silence, and can accept the next generation.
    virtual bool idle() const noexcept = 0;
    virtual std::uint64_t underruns() const noexcept = 0;
};

// One serialized pump per robot. Bind the negotiated downlink duration of the
// supplied codec. Keep dependencies alive through the last terminal callback.
// While live, grant exclusive codec and port access with no pending uploads.
// FW-018/020 validate socket, turn, ID order and media before admission.
class Playout {
  public:
    Playout(opus::Codec &codec, unsigned frame_ms, const hal::MonotonicClock &clock,
            hal::AudioPlayback &port, PlaybackPool &pool, hal::BufferHandle first) noexcept;
    ~Playout();
    Playout(const Playout &) = delete;
    Playout &operator=(const Playout &) = delete;

    // Begin only after drain report or cancellation, all loan returns and port idle.
    // Busy retains nothing. Retry the same packet or cancel on backpressure.
    // A validated padded packet reserves capacity but advances no valid samples.
    hal::Status begin(PlaybackStream stream) noexcept;
    hal::Status packet(hal::Generation generation, wire::Header header,
                       const opus::Packet &data) noexcept;
    hal::Status end(PlaybackStream stream, wire::MediaEnd boundary) noexcept;

    // For independently paced TX, deliver each device advance in owner order
    // before poll. Timestamp at consumption on the shared clock, never at delivery.
    // through is the exclusive 24 kHz media position, including partial blocks
    // and excluding underrun silence. Only HAL callbacks return loan ownership.
    // Stale notifications have no effect. A late advance fences the stream.
    hal::Status rendered(PlaybackStream stream, wire::Count through,
                         hal::MonotonicTime at) noexcept;

    // Pump independently of the writer, including while reclaiming cancelled
    // loans. Errors fence locally and require turn cancellation. Take reports
    // only with writer capacity, discarding uncommitted reports on a fence.
    hal::Status poll() noexcept;
    std::optional<Report> report() noexcept;

    // Fence, stop TX and purge synchronously. Supply the original local detection
    // time. While control is unwritten, recheck cancel with that same time,
    // even after the snapshot is ready. A timeout from cancel or fenced poll
    // requires transport abort. Keep polling to reclaim, never send after timeout.
    // The FEN-3 snapshot is stable once all prefix completions have arrived.
    hal::Status cancel(PlaybackStream stream, hal::MonotonicTime detected) noexcept;
    std::optional<wire::Cancelled> cancelled(PlaybackStream stream) const noexcept;

    unsigned prime_packets() const noexcept;
    std::uint64_t overflows() const noexcept { return overflows_; }

  private:
    enum class Phase { idle, priming, playing, stopping, fenced, drained };
    struct Loan {
        hal::Operation op{};
        unsigned samples{};
    };
    static constexpr unsigned slots = 7;
    static constexpr unsigned max_samples = 240 * 24;
    bool live() const noexcept { return phase_ == Phase::priming || phase_ == Phase::playing; }
    bool matches(PlaybackStream stream) const noexcept {
        return stream.id == stream_.id && stream.generation.value == stream_.generation.value;
    }
    void check() const noexcept {
        MIKROBI_INVARIANT(head_ < slots && loans_ <= slots);
        MIKROBI_INVARIANT(played_ <= submitted_ && submitted_ <= valid_);
        MIKROBI_INVARIANT(accepted_ - played_ / frame_ <= max_samples / frame_);
        MIKROBI_INVARIANT(valid_ - played_ <= max_samples);
        MIKROBI_INVARIANT(!sealed_ || (ended_ && submitted_ == valid_));
        MIKROBI_INVARIANT(!live() || stream_.generation.value != 0);
        MIKROBI_INVARIANT(phase_ != Phase::drained || (ended_ && !loans_ && played_ == valid_));
        MIKROBI_INVARIANT(phase_ != Phase::fenced || !loans_);
        MIKROBI_INVARIANT(live() || decoded_.valid.value == 0);
        MIKROBI_INVARIANT(!abort_transport_ || !live());
    }
    void arrival(std::uint64_t now) noexcept;
    void observe_gaps() noexcept;
    void seal() noexcept;
    hal::Status abort_status(std::uint64_t detected_us) noexcept;
    hal::Status fail(hal::Status why) noexcept;
    hal::Status refill() noexcept;
    hal::Status submit() noexcept;
    static void complete(void *owner, const hal::PlayedAudio &event) noexcept;

    opus::Codec &codec_;
    const unsigned frame_;
    const hal::MonotonicClock &clock_;
    hal::AudioPlayback &port_;
    PlaybackPool &pool_;
    const hal::BufferHandle first_;
    PlaybackStream stream_{};
    Phase phase_ = Phase::idle;
    unsigned target_ms_ = 40, stable_{}, goal_{};
    std::uint64_t arrival_us_{}, progress_us_{}, report_us_{}, abort_us_{}, overflows_{};
    std::uint64_t initial_gaps_{}, gaps_{};
    wire::Count accepted_{}, valid_{}, submitted_{}, played_{};
    bool padded_{}, ended_{}, sealed_{}, abort_transport_{};
    opus::Output decoded_{};
    std::array<Loan, slots> queue_{};
    unsigned head_{}, loans_{};
    hal::Status failure_ = hal::Status::ok;
};
} // namespace mikrobi::audio
#endif
