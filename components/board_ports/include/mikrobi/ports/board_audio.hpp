#ifndef MIKROBI_PORTS_BOARD_AUDIO_HPP
#define MIKROBI_PORTS_BOARD_AUDIO_HPP

#include "mikrobi/app/sound.hpp"
#include "mikrobi/audio/driver/duplex.hpp"
#include "mikrobi/audio/stream.hpp"

namespace mikrobi::ports {

// The microphone: blocks of 10 ms at 24 kHz. Positions count from the first block of a generation
// and jump over lost ones. Blocks wait in the DMA ring while nobody lends a slot.
class BoardCapture final : public hal::AudioCapture, public audio::Stream<hal::CapturedAudio> {
  public:
    BoardCapture(audio::Pool &pool, const hal::MonotonicClock &clock,
                 audio::driver::Duplex &duplex) noexcept
        : Stream(pool, clock), duplex_(duplex) {}
    hal::Status capture(hal::Request request, hal::Buffer output, hal::SampleRate rate,
                        hal::Receiver<hal::CapturedAudio> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    void end_all(hal::Status reason) noexcept;

    audio::driver::Duplex &duplex_;
    std::uint64_t first_ = 0; // Of this generation, on the clock of the driver.
    bool started_ = false;
};

// The speaker: blocks of up to 10 ms at 24 kHz. A result comes when the DMA has sent the block.
//
// After a cancel, the driver may still send up to 12 ms, which nothing can stop. The results come
// at the next poll nevertheless and count these samples as rendered, because the turn needs its
// final count at once.
class BoardPlayback final : public hal::AudioPlayback, public audio::Stream<hal::PlayedAudio> {
  public:
    BoardPlayback(audio::Pool &pool, const hal::MonotonicClock &clock,
                  audio::driver::Duplex &duplex) noexcept
        : Stream(pool, clock, audio::live_playback_loans), duplex_(duplex) {}
    hal::Status play(hal::Request request, hal::AudioBlock block,
                     hal::Receiver<hal::PlayedAudio> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

    std::uint64_t accepted() const noexcept { return accepted_; }
    std::uint64_t written() const noexcept { return written_; }
    // Of live jobs, when the DMA has sent their block. Silence is not in it.
    std::uint64_t rendered() const noexcept { return rendered_; }

  private:
    void collect() noexcept;
    bool expired() noexcept;
    void write() noexcept;
    void purge(hal::Status reason) noexcept;

    audio::driver::Duplex &duplex_;
    std::uint64_t accepted_ = 0, written_ = 0, rendered_ = 0; // Samples since the start.
    unsigned in_driver_ = 0;                                  // Writes of live jobs.
    unsigned abandoned_ = 0; // Writes before them whose jobs have ended.
    bool sealed_ = false;
};

// Microphone and speaker of the board as one sound, for the audio task. The task starts and stops
// the driver, and it waits on the I2S port between two polls.
class BoardSound final : public app::Sound {
  public:
    BoardSound(audio::driver::Duplex &duplex, const hal::MonotonicClock &clock) noexcept
        : duplex_(duplex), capture_(pool_, clock, duplex), playback_(pool_, clock, duplex) {}

    hal::AudioCapture &capture() noexcept override { return capture_; }
    hal::AudioPlayback &playback() noexcept override { return playback_; }
    dsp::Source source() const noexcept override { return dsp::Source::capture24; }
    // 3.0 or +9.5 dB on top of the analog 24 dB. The first trial heard its user badly without it,
    // and the earlier firmware of this board uses the same.
    static constexpr std::uint16_t speech_gain_q8 = 768;
    std::uint16_t gain_q8() const noexcept override { return speech_gain_q8; }
    bool capture_idle() const noexcept override { return capture_.state() == audio::State::idle; }
    bool capturing() const noexcept override { return capture_.state() == audio::State::running; }
    std::uint64_t accepted() const noexcept override { return playback_.accepted(); }
    std::uint64_t written() const noexcept override { return playback_.written(); }
    std::uint8_t loudness() const noexcept override { return playback_.sounds(); }

    std::array<std::int16_t, 240> &samples(hal::BufferHandle handle) noexcept override {
        return pool_.samples(handle);
    }
    void seal() noexcept override { playback_.drain(); }
    bool idle() const noexcept override { return playback_.state() == audio::State::idle; }
    std::uint64_t underruns() const noexcept override {
        return duplex_.playback().counts().underruns;
    }
    std::uint64_t consumed() const noexcept override { return playback_.rendered(); }

  private:
    audio::driver::Duplex &duplex_;
    audio::Pool pool_;
    BoardCapture capture_;
    BoardPlayback playback_;
};

} // namespace mikrobi::ports

#endif
