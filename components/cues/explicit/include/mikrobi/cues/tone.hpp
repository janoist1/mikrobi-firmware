#ifndef MIKROBI_CUES_TONE_HPP
#define MIKROBI_CUES_TONE_HPP

#include <cstdint>

namespace mikrobi::cues {

// There is no sound for the start of listening: it would cost the first word (see explicit.hpp).
enum class Cue : std::uint8_t {
    heard,   // The end of the question was heard.
    unclear, // Nothing was understood.
    sorry,   // "I could not do that."
};

// One cue as samples at 24 kHz, made from a few numbers. Starts and ends in silence.
class Tone {
  public:
    static constexpr unsigned rate = 24000;
    static constexpr int peak = 5000; // -16 dB of full scale. The codec sets the volume.

    explicit Tone(Cue cue) noexcept;
    // Writes up to `count` samples. Less, and in the end zero, once the cue is over.
    unsigned read(std::int16_t *out, unsigned count) noexcept;

  private:
    void begin() noexcept;

    Cue cue_;
    unsigned note_ = 0, at_ = 0, length_ = 0; // The samples of this note.
    float step_ = 0, last_ = 0, before_ = 0;  // Of the oscillator.
};

} // namespace mikrobi::cues

#endif
