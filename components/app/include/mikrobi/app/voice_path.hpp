#ifndef MIKROBI_APP_VOICE_PATH_HPP
#define MIKROBI_APP_VOICE_PATH_HPP

#include <array>
#include <cstdint>
#include <optional>

#include "mikrobi/app/marker.hpp"
#include "mikrobi/app/sound.hpp"
#include "mikrobi/app/voice.hpp"
#include "mikrobi/audio/stream.hpp"
#include "mikrobi/cues/player.hpp"
#include "mikrobi/opus/codec.hpp"
#include "mikrobi/wake/queue.hpp"

namespace mikrobi::app {

// Everything between the audio ports and the wire: front end, clean history, codec and playout.
// It knows streams but neither turns nor sockets. One owner, no blocking, no allocation after
// construction. Capture runs from the first poll until close, whatever the session does.
class VoicePath : public Voice, private opus::Meter {
  public:
    // `tail` is the acoustic tail after playback in 16 kHz samples. Everything is borrowed.
    // `ears` gets the capture before the speech gain, but nothing while an upload is open, while
    // the robot speaks or plays a cue, and in the tail after it. There is no interruption by voice.
    VoicePath(const hal::MonotonicClock &clock, Sound &sound, hal::SampleDuration tail,
              diag::Recorder *recorder = nullptr, wake::Queue *ears = nullptr) noexcept;
    ~VoicePath() override = default;
    VoicePath(const VoicePath &) = delete;
    VoicePath &operator=(const VoicePath &) = delete;

    // Stop both ports. Poll until closed before destruction.
    void close() noexcept;
    bool closed() const noexcept;

    bool configure(const Format &format) noexcept override;
    hal::Status poll() noexcept override; // Pumps both ports.
    void follow(diag::Attempt attempt) noexcept override { marker_.follow(attempt); }
    std::uint64_t heard() const noexcept override { return front_.next().value; }
    void arm(std::uint64_t speech) noexcept override;
    void arm_resume() noexcept override;
    std::optional<wire::Count> open() noexcept override;
    bool deaf() const noexcept override { return false; } // Its calls are never lost.
    void upload(wire::Count stream) noexcept override;
    audio::CaptureStatus encode(Upload &out) noexcept override;
    void finish() noexcept override;
    bool finished() const noexcept override { return end_ && *end_ == position_ && !filled_; }
    wire::MediaEnd uploaded() const noexcept override { return {packets_, samples_}; }
    Level level() const noexcept override;
    void close_upload() noexcept override;

    hal::Status begin(wire::Count stream) noexcept override;
    hal::Status packet(const wire::Header &header, wire::Text payload) noexcept override;
    hal::Status end(wire::MediaEnd boundary) noexcept override;
    bool full() const noexcept override { return playout_ && playout_->full(); }
    bool sounding() const noexcept override { return sound_.accepted() != before_; }
    std::optional<wire::Playout> report() noexcept override;
    Muted mute(wire::Count reported, std::uint64_t detected_us) noexcept override;
    void cue(cues::Cue what) noexcept override;

    // A new speech gain and a new tail after playback. False, and nothing changes, while an upload
    // is open and while something sounds. No later upload has speech of both gains.
    bool tune(std::uint16_t gain_q8, hal::SampleDuration tail) noexcept;

    // Of what the speaker plays now, for the mouth.
    std::uint8_t loudness() const noexcept { return sound_.loudness(); }
    std::uint64_t gaps() const noexcept { return front_.dropped_blocks(); }
    std::uint64_t underruns() const noexcept { return sound_.underruns(); }

  private:
    opus::Usage read() const noexcept override { return {}; } // Nobody measures the worker yet.

    void lend() noexcept;
    hal::Status listen(hal::SamplePosition first, hal::BufferHandle slot, dsp::Frame &out) noexcept;
    void mark(diag::Event event) noexcept;
    void mark_speech(bool voiced) noexcept;
    void captured(const hal::CapturedAudio &event) noexcept;
    audio::CaptureStatus fill(unsigned frame) noexcept;
    hal::Status encode_frame(unsigned frame, Upload &out) noexcept;
    void measure(const std::int16_t *speech, wire::Count count) noexcept;
    void silent() noexcept;
    void quiet() noexcept;
    void end_cue() noexcept;

    const hal::MonotonicClock &clock_;
    Sound &sound_;
    Marker marker_;
    dsp::EnergyVad vad_;
    dsp::FrontEnd front_;
    wake::Queue *const ears_;
    audio::History history_;
    opus::Storage storage_;
    std::optional<opus::Codec> codec_;
    std::optional<audio::Playout> playout_;
    cues::Player cues_;
    opus::Output coded_;

    // Capture port bookkeeping.
    std::uint64_t capture_generation_ = 1, capture_sequence_ = 0, capture_base_ = 0;
    std::array<bool, audio::normal_loans> lent_{};
    bool closing_ = false;
    bool restart_ = false;

    // Local generations never repeat, also across reconnects.
    std::uint64_t generation_ = 0;
    std::uint64_t playing_ = 0;   // The latest playback episode, a reply or a cue.
    std::uint64_t uploading_ = 0; // Zero while no capture is open.
    audio::PlaybackStream stream_{};
    std::uint64_t before_ = 0, unheard_ = 0; // Of the speaker, when the stream began.
    bool voiced_ = false;
    bool audible_ = false; // The history still waits for the end of the sound.
    bool cueing_ = false;  // The same for a cue. Never both.

    bool resume_ = false;
    std::uint64_t mark_ = 0;
    std::uint64_t tail_;
    std::uint64_t clean_ = 0; // The end of the last acoustic tail.
    unsigned up_ms_ = 20;
    wire::Count up_stream_ = 0, packets_ = 0, samples_ = 0;
    std::uint32_t peak_ = 0, clips_ = 0; // Of the samples_ so far.
    std::uint64_t energy_ = 0;
    std::array<std::int16_t, 960 + 160> speech_{};
    std::size_t filled_ = 0;
    std::uint64_t position_ = 0; // On the capture clock, the end of what was read.
    std::optional<std::uint64_t> end_;
};

} // namespace mikrobi::app

#endif
