#ifndef MIKROBI_HOST_APP_MEDIA_HPP
#define MIKROBI_HOST_APP_MEDIA_HPP

#include "audio/audio.hpp"
#include "mikrobi/app/voice_path.hpp"

namespace mikrobi::app {

// Passes playback through and hashes every accepted block, so two runs can compare samples.
class PlaybackTap final : public hal::AudioPlayback {
  public:
    PlaybackTap(audio::Playback &port, audio::Pool &pool) noexcept : port_(port), pool_(pool) {}
    hal::Status play(hal::Request request, hal::AudioBlock block,
                     hal::Receiver<hal::PlayedAudio> receiver) noexcept override;
    void poll() noexcept override { port_.poll(); }
    void cancel(hal::Generation through) noexcept override { port_.cancel(through); }

    std::uint64_t digest() const noexcept { return digest_; } // FNV-1a over PCM16, low byte first.
    std::uint64_t samples() const noexcept { return samples_; }

  private:
    audio::Playback &port_;
    audio::Pool &pool_;
    std::uint64_t digest_ = 14695981039346656037ULL;
    std::uint64_t samples_ = 0;
};

// The audio ports of the host as the sound of a robot.
class HostSound final : public Sound {
  public:
    HostSound(const hal::MonotonicClock &clock, audio::Input &input, audio::Output &output) noexcept
        : output_(output), capture_(pool_, clock, input), playback_(pool_, clock, output),
          tap_(playback_, pool_) {}

    hal::AudioCapture &capture() noexcept override { return capture_; }
    hal::AudioPlayback &playback() noexcept override { return tap_; }
    dsp::Source source() const noexcept override { return dsp::Source::native16; }
    bool capture_idle() const noexcept override { return capture_.state() == audio::State::idle; }
    bool capturing() const noexcept override { return capture_.state() == audio::State::running; }
    std::uint64_t accepted() const noexcept override { return tap_.samples(); }
    std::uint64_t written() const noexcept override { return playback_.counts().host_frames; }
    std::uint8_t loudness() const noexcept override { return playback_.sounds(); }

    std::array<std::int16_t, 240> &samples(hal::BufferHandle handle) noexcept override {
        return pool_.samples(handle);
    }
    void seal() noexcept override { playback_.drain(); }
    bool idle() const noexcept override { return playback_.state() == audio::State::idle; }
    std::uint64_t underruns() const noexcept override { return playback_.counts().underruns; }
    // Written to the device less what still waits in it.
    std::uint64_t consumed() const noexcept override;

    const PlaybackTap &tap() const noexcept { return tap_; }
    const audio::Counts &capture_counts() const noexcept { return capture_.counts(); }

  private:
    audio::Output &output_;
    audio::Pool pool_;
    audio::Capture capture_;
    audio::Playback playback_;
    PlaybackTap tap_;
};

// Holds the ports, so that they exist before the path that borrows them.
struct HostPorts {
    HostSound sound;
};

// The voice of the sim robot.
class Media final : private HostPorts, public VoicePath {
  public:
    Media(const hal::MonotonicClock &clock, audio::Input &input, audio::Output &output,
          hal::SampleDuration tail) noexcept
        : HostPorts{{clock, input, output}}, VoicePath(clock, sound, tail) {}

    const PlaybackTap &played() const noexcept { return sound.tap(); }
    const audio::Counts &capture_counts() const noexcept { return sound.capture_counts(); }
};

} // namespace mikrobi::app

#endif
