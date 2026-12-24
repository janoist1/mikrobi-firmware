#ifndef MIKROBI_APP_VOICE_HPP
#define MIKROBI_APP_VOICE_HPP

#include <array>
#include <cstdint>
#include <optional>

#include "mikrobi/audio/history.hpp"
#include "mikrobi/cues/tone.hpp"
#include "mikrobi/diagnostics/recorder.hpp"
#include "mikrobi/wire/streams.hpp"

namespace mikrobi::app {

// One encoded upload packet, ready for the socket.
struct Upload {
    std::array<char, wire::header_bytes + wire::cap_max> bytes{};
    std::size_t size = 0;
    wire::Text text() const noexcept { return {bytes.data(), size}; }
};

// How loud the speech of one upload was, after the gain. Full scale is 32768.
struct Level {
    std::uint32_t peak{}, rms{};
    std::uint32_t clips{}; // Samples at full scale.
};

// What the server and the robot agreed on for one session.
struct Format {
    wire::Count up_ms = 20, down_ms = 20, max_payload = wire::cap_min;
};

// The voice of the robot as Link sees it: streams, but neither devices nor tasks. The owner of the
// session makes every call. VoicePath does the work itself, RemoteVoice lets another task do it.
class Voice {
  public:
    virtual ~Voice() = default;

    // Install the negotiated profile. False while output of an earlier session is still draining.
    virtual bool configure(const Format &format) noexcept = 0;
    // Once per pass of the owner. Reports the first playback failure since the last call.
    virtual hal::Status poll() noexcept = 0;

    // What follows belongs to this turn of the diagnostics.
    virtual void follow(diag::Attempt attempt) noexcept = 0;

    // The current position of the capture clock.
    virtual std::uint64_t heard() const noexcept = 0;
    // Speech starts at this position, or as close to it as the clean history still reaches.
    virtual void arm(std::uint64_t mark) noexcept = 0;
    // Speech starts at the end of the acoustic tail.
    virtual void arm_resume() noexcept = 0;
    // The size of the clean prefix once the armed capture is open. Call until it has a value.
    virtual std::optional<wire::Count> open() noexcept = 0;
    // The capture is lost: it cannot open, or go on, before it is armed again.
    virtual bool deaf() const noexcept = 0;
    virtual void upload(wire::Count stream) noexcept = 0;
    // ok fills one packet, wait needs more speech, everything else ends the capture.
    virtual audio::CaptureStatus encode(Upload &out) noexcept = 0;
    // End the upload at the current capture position. The rest still has to be encoded.
    virtual void finish() noexcept = 0;
    virtual bool finished() const noexcept = 0;
    virtual wire::MediaEnd uploaded() const noexcept = 0;
    // Of the latest upload, also after its end.
    virtual Level level() const noexcept = 0;
    virtual void close_upload() noexcept = 0;

    virtual hal::Status begin(wire::Count stream) noexcept = 0;
    virtual hal::Status packet(const wire::Header &header, wire::Text payload) noexcept = 0;
    virtual hal::Status end(wire::MediaEnd boundary) noexcept = 0;
    // The next packet of the live stream has to wait for playback.
    virtual bool full() const noexcept = 0;
    virtual bool sounding() const noexcept = 0;
    virtual std::optional<wire::Playout> report() noexcept = 0;
    struct Muted {
        wire::Count played{};
        bool in_time{}; // False requires a transport abort.
    };
    virtual Muted mute(wire::Count reported, std::uint64_t detected_us) noexcept = 0;

    // A short sound of the robot itself. Dropped while an upload or a reply is open. A new start or
    // reply ends it, and like a reply it never gets into an upload.
    virtual void cue(cues::Cue what) noexcept = 0;
};

} // namespace mikrobi::app

#endif
