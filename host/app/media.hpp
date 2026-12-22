#ifndef MIKROBI_HOST_APP_MEDIA_HPP
#define MIKROBI_HOST_APP_MEDIA_HPP

#include <array>
#include <cstdint>
#include <optional>

#include "audio/audio.hpp"
#include "mikrobi/audio/history.hpp"
#include "mikrobi/audio/playout.hpp"
#include "mikrobi/dsp/front_end.hpp"
#include "mikrobi/opus/codec.hpp"
#include "mikrobi/wire/streams.hpp"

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

// One encoded upload packet, ready for the socket.
struct Upload {
    std::array<char, wire::header_bytes + wire::cap_max> bytes{};
    std::size_t size = 0;
    wire::Text text() const noexcept { return {bytes.data(), size}; }
};

// Everything between the audio ports and the wire: front end, clean history, codec and playout.
// It knows streams but neither turns nor sockets. One owner, no blocking, no allocation after
// construction. Capture runs from the first poll until close, whatever the session does.
class Media final : private audio::PlaybackPool, private opus::Meter {
  public:
    // `tail` is the acoustic tail after playback in 16 kHz samples.
    Media(const hal::MonotonicClock &clock, audio::Input &input, audio::Output &output,
          hal::SampleDuration tail) noexcept;
    ~Media() override = default;
    Media(const Media &) = delete;
    Media &operator=(const Media &) = delete;

    // Install the negotiated profile. False while output of an earlier session is still draining.
    bool configure(const wire::Ack &profile) noexcept;
    // Pump both ports. Reports the first playback failure since the last call.
    hal::Status poll() noexcept;
    // Stop both ports. Poll until closed before destruction.
    void close() noexcept;
    bool closed() const noexcept;

    // The current position of the capture clock.
    std::uint64_t heard() const noexcept { return front_.next().value; }
    // Speech starts at this position, or as close to it as the clean history still reaches.
    void arm(std::uint64_t mark) noexcept;
    // Speech starts at the end of the acoustic tail.
    void arm_resume() noexcept;
    // The size of the clean prefix once the armed capture is open. Call until it has a value.
    std::optional<wire::Count> open() noexcept;
    void upload(wire::Count stream) noexcept;
    // ok fills one packet, wait needs more speech, everything else ends the capture.
    audio::CaptureStatus encode(Upload &out) noexcept;
    // End the upload at the current capture position. The rest still has to be encoded.
    void finish() noexcept;
    bool finished() const noexcept { return end_ && *end_ == position_ && !filled_; }
    wire::MediaEnd uploaded() const noexcept { return {packets_, samples_}; }
    void close_upload() noexcept;

    hal::Status begin(wire::Count stream) noexcept;
    hal::Status packet(const wire::Header &header, wire::Text payload) noexcept;
    hal::Status end(wire::MediaEnd boundary) noexcept;
    // The next packet of the live stream has to wait for playback.
    bool full() const noexcept { return playout_ && playout_->full(); }
    bool sounding() const noexcept { return tap_.samples() != before_; }
    std::optional<wire::Playout> report() noexcept;
    struct Muted {
        wire::Count played{};
        bool in_time{}; // False requires a transport abort.
    };
    Muted mute(wire::Count reported, std::uint64_t detected_us) noexcept;

    const PlaybackTap &played() const noexcept { return tap_; }
    const audio::Counts &capture_counts() const noexcept { return capture_.counts(); }
    std::uint64_t gaps() const noexcept { return front_.dropped_blocks(); }
    std::uint64_t underruns() const noexcept override { return playback_.counts().underruns; }

  private:
    std::array<std::int16_t, 240> &samples(hal::BufferHandle handle) noexcept override {
        return pool_.samples(handle);
    }
    void seal() noexcept override { playback_.drain(); }
    // Written to the device less what still waits in it.
    std::uint64_t consumed() const noexcept override;
    bool idle() const noexcept override { return playback_.state() == audio::State::idle; }
    opus::Usage read() const noexcept override { return {}; } // The host measures no worker.

    void lend() noexcept;
    void captured(const hal::CapturedAudio &event) noexcept;
    audio::CaptureStatus fill(unsigned frame) noexcept;
    hal::Status encode_frame(unsigned frame, Upload &out) noexcept;
    void silent() noexcept;

    const hal::MonotonicClock &clock_;
    audio::Output &output_;
    audio::Pool pool_;
    audio::Capture capture_;
    audio::Playback playback_;
    PlaybackTap tap_;
    dsp::EnergyVad vad_;
    dsp::FrontEnd front_;
    audio::History history_;
    opus::Storage storage_;
    std::optional<opus::Codec> codec_;
    std::optional<audio::Playout> playout_;
    opus::Output coded_;

    // Capture port bookkeeping.
    std::uint64_t capture_generation_ = 1, capture_sequence_ = 0, capture_base_ = 0;
    std::array<bool, audio::normal_loans> lent_{};
    bool closing_ = false;
    bool restart_ = false;

    // Local generations never repeat, also across reconnects.
    std::uint64_t generation_ = 0;
    std::uint64_t playing_ = 0;   // The latest playback episode.
    std::uint64_t uploading_ = 0; // Zero while no capture is open.
    audio::PlaybackStream stream_{};
    std::uint64_t before_ = 0;
    bool audible_ = false; // The history still waits for the end of the sound.

    bool resume_ = false;
    std::uint64_t mark_ = 0;
    const std::uint64_t tail_;
    std::uint64_t clean_ = 0; // The end of the last acoustic tail.
    unsigned up_ms_ = 20;
    wire::Count up_stream_ = 0, packets_ = 0, samples_ = 0;
    std::array<std::int16_t, 960 + 160> speech_{};
    std::size_t filled_ = 0;
    std::uint64_t position_ = 0; // On the capture clock, the end of what was read.
    std::optional<std::uint64_t> end_;
};

} // namespace mikrobi::app

#endif
