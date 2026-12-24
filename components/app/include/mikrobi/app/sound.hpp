#ifndef MIKROBI_APP_SOUND_HPP
#define MIKROBI_APP_SOUND_HPP

#include "mikrobi/audio/playout.hpp"
#include "mikrobi/dsp/front_end.hpp"
#include "mikrobi/hal/audio_capture.hpp"

namespace mikrobi::app {

// Microphone and speaker of one robot, for one owner. Both ports share pool 1. Slots 0 to 3 are for
// capture and the seven behind them for playback. The pool gives access to all of them.
class Sound : public audio::PlaybackPool {
  public:
    virtual hal::AudioCapture &capture() noexcept = 0;
    virtual hal::AudioPlayback &playback() noexcept = 0;

    // What one 10 ms block of the microphone is.
    virtual dsp::Source source() const noexcept = 0;
    // Of the speech, 256 is unity. The microphone of a board may be too quiet for the recognizer.
    virtual std::uint16_t gain_q8() const noexcept { return 256; }
    virtual bool capture_idle() const noexcept = 0;
    // Takes more loans of the current generation.
    virtual bool capturing() const noexcept = 0;

    // Samples that the playback port accepted since the start.
    virtual std::uint64_t accepted() const noexcept = 0;
    // Grows whenever a poll of the playback port has handed something to the device.
    virtual std::uint64_t written() const noexcept = 0;
    // Of what the speaker plays now, see audio::loudness.
    virtual std::uint8_t loudness() const noexcept = 0;
};

} // namespace mikrobi::app

#endif
