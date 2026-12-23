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
    // Samples the device has consumed, at any rate or origin. Must move at least once
    // per 10 ms block, and only when the device does. A device that sends silence while a
    // block waits must leave it out, or a reply that never sounds looks like progress.
    // For the host port: counts().host_frames - queued(false).
    virtual std::uint64_t consumed() const noexcept = 0;
};

// One serialized pump per robot. Bind the negotiated downlink duration of the
// supplied codec. Keep dependencies alive through the last terminal callback.
// While live, grant exclusive codec and port access with no pending uploads.
// FW-018/020 validate socket, turn, ID order and media before admission.
class Playout {
  public:
    // Own abort work ends within 100 ms. Reserve one pump interval until a poll
    // sees the trigger, a late wake, a ready-queue pass and transport teardown.
    static constexpr unsigned abort_limit_us = 100000, pump_us = 10000, wake_lag_us = 20000,
                              ready_pass_us = 10000, teardown_us = 5000;
    static constexpr unsigned abort_trigger_us =
        abort_limit_us - pump_us - wake_lag_us - ready_pass_us - teardown_us;
    // Two separate clocks end a stream. The device gets 1 s to take samples it was given.
    // The network gets 10 s from the last packet to the next one or media_end. A pong and the
    // server's own wait for speech have the same limit. Before the first packet the reply limit
    // of the turn applies.
    static constexpr unsigned device_limit_us = 1000000, network_limit_us = 10000000;
    // Media waits this long for the rest of its prime, twice the longest one. Then it plays.
    static constexpr unsigned prime_hold_us = 200000;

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
    // The next packet of the live stream has to wait for playback. A full stream is
    // always past its prime, so it makes room, or the progress limit fences it.
    bool full() const noexcept {
        return live() && !ended_ && !padded_ &&
               accepted_ - played_ / frame_ >= max_samples / frame_;
    }

    // Pump every 10 ms independently of the writer, including while reclaiming
    // cancelled loans. Errors fence locally and require turn cancellation. A
    // timed_out from the poll that fences is a stall of the network or the device, no
    // transport verdict. Call cancel, whose result decides about the transport. Take reports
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
    void observe_gaps(bool running) noexcept;
    void observe_progress(bool rendering) noexcept;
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
    std::uint64_t arrival_us_{}, held_us_{}, progress_us_{}, report_us_{}, abort_us_{},
        overflows_{};
    std::uint64_t initial_gaps_{}, gaps_{}, consumed_{};
    wire::Count accepted_{}, valid_{}, submitted_{}, played_{};
    bool padded_{}, ended_{}, sealed_{}, abort_transport_{};
    opus::Output decoded_{};
    std::array<Loan, slots> queue_{};
    unsigned head_{}, loans_{};
    hal::Status failure_ = hal::Status::ok;
};
} // namespace mikrobi::audio
#endif
