#ifndef MIKROBI_APP_REMOTE_VOICE_HPP
#define MIKROBI_APP_REMOTE_VOICE_HPP

#include <atomic>

#include "mikrobi/app/voice.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

namespace mikrobi::app {

// How the two tasks wake each other. Every implementation has to keep a ring that comes before the
// wait. A wait may also return early.
struct Bells {
    virtual ~Bells() = default;
    virtual void ring_audio() noexcept = 0;
    virtual void ring_caller() noexcept = 0;
    // For the caller only. The audio task waits for its device, and a ring ends that wait too.
    virtual void await_audio(std::uint32_t limit_us) noexcept = 0;
};

// The voice for the task that owns the session, while another task owns the devices. One block goes
// back and forth. Its atomic state says who may touch it, so there is no lock, no queue and no
// allocation. The caller waits for the answer, but never longer than the limit. The audio task
// never waits for the caller.
//
// Keep it in internal RAM, because of the atomic state.
class RemoteVoice final : public Voice {
  public:
    // One call has to fit in the 100 ms that an abort may take. The longest work ahead of it is one
    // packet to encode and one to decode.
    static constexpr std::uint32_t limit_us = 60'000;

    RemoteVoice(Bells &bells, const hal::MonotonicClock &clock) noexcept
        : bells_(bells), clock_(clock) {}

    // For the audio task, after each wait: moves the voice on and carries out a waiting call.
    void serve(Voice &voice) noexcept;
    // Calls that the audio task did not finish in time. Each of them has failed for the caller. Any
    // task may ask.
    std::uint32_t timeouts() const noexcept { return timeouts_.load(std::memory_order_relaxed); }

    bool configure(const Format &format) noexcept override;
    hal::Status poll() noexcept override;
    void follow(diag::Attempt attempt) noexcept override;
    // These know the state of the latest call. Link makes one per pass at least.
    std::uint64_t heard() const noexcept override { return seen_.heard; }
    bool finished() const noexcept override { return seen_.finished; }
    wire::MediaEnd uploaded() const noexcept override { return seen_.uploaded; }
    Level level() const noexcept override { return seen_.level; }
    bool full() const noexcept override { return seen_.full; }
    bool sounding() const noexcept override { return seen_.sounding; }

    void arm(std::uint64_t mark) noexcept override;
    void arm_resume() noexcept override;
    std::optional<wire::Count> open() noexcept override;
    bool deaf() const noexcept override { return deaf_; }
    void upload(wire::Count stream) noexcept override;
    audio::CaptureStatus encode(Upload &out) noexcept override;
    void finish() noexcept override;
    void close_upload() noexcept override;
    hal::Status begin(wire::Count stream) noexcept override;
    hal::Status packet(const wire::Header &header, wire::Text payload) noexcept override;
    hal::Status end(wire::MediaEnd boundary) noexcept override;
    std::optional<wire::Playout> report() noexcept override;
    Muted mute(wire::Count reported, std::uint64_t detected_us) noexcept override;
    void cue(cues::Cue what) noexcept override;

  private:
    enum class Owner : std::uint8_t { caller, posted, audio, answered };
    enum class Call : std::uint8_t {
        configure,
        poll,
        follow,
        arm,
        arm_resume,
        open,
        upload,
        encode,
        finish,
        close_upload,
        begin,
        packet,
        end,
        report,
        mute,
        cue,
    };
    struct Seen {
        std::uint64_t heard{};
        wire::MediaEnd uploaded{};
        Level level{};
        bool finished{}, full{}, sounding{};
    };
    struct Block {
        Call call{};
        // What the call needs.
        Format format;
        diag::Attempt attempt;
        std::uint64_t time{};  // Of the mark or the detection.
        wire::Count count{};   // A stream or a report.
        wire::Header header{}; // Its payload is in the packet.
        wire::MediaEnd boundary{};
        cues::Cue cue{};
        // What it gives. The packet serves both ways.
        bool good{};
        hal::Status status{};
        audio::CaptureStatus capture{};
        std::optional<wire::Count> opened;
        std::optional<wire::Playout> report;
        Muted muted;
        Upload packet;
        Seen seen;
    };

    // The free block, or null while the audio task still works on a call that timed out.
    Block *prepare(Call call) noexcept;
    // True once the answer is in the block.
    bool send() noexcept;
    bool lost() noexcept;
    void send_only(Call call) noexcept;
    void run(Voice &voice) noexcept;
    void run_reply(Voice &voice) noexcept;

    Bells &bells_;
    const hal::MonotonicClock &clock_;
    std::atomic<Owner> owner_{Owner::caller};
    Block block_;
    // The caller's own.
    Seen seen_;
    std::atomic<std::uint32_t> timeouts_{0};
    bool deaf_ = false; // A capture call was lost, so the capture is not what the caller thinks.
    // The audio task's own.
    hal::Status failure_ = hal::Status::ok; // The first one since the caller asked.
};

} // namespace mikrobi::app

#endif
