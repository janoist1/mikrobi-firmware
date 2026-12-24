#include "mikrobi/cues/tone.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace mikrobi::cues {
namespace {
struct Note {
    float hz;
    unsigned ms; // Zero for none.
};
// Original to this project. High enough for a small loudspeaker.
constexpr std::array<std::array<Note, 2>, 3> cues{{
    {{{659.3F, 80}, {}}},            // heard: one short note.
    {{{523.3F, 90}, {698.5F, 130}}}, // unclear: rises like a question.
    {{{622.3F, 110}, {466.2F, 180}}} // sorry: falls.
}};
constexpr unsigned attack = Tone::rate / 125; // 8 ms, so that no note clicks.
} // namespace

Tone::Tone(Cue cue) noexcept : cue_(cue) { begin(); }

void Tone::begin() noexcept {
    const auto &notes = cues[static_cast<std::size_t>(cue_)];
    at_ = length_ = 0;
    if (note_ < notes.size()) {
        const float angle = 2 * 3.14159265F * notes[note_].hz / Tone::rate;
        length_ = notes[note_].ms * (Tone::rate / 1000);
        step_ = 2 * std::cos(angle);
        last_ = -std::sin(angle); // So that the first sample is zero.
        before_ = -std::sin(2 * angle);
    }
}

// An oscillator of two multiplications, because the audio task has no time for a sine each.
unsigned Tone::read(std::int16_t *out, unsigned count) noexcept {
    unsigned done = 0;
    while (done < count && length_ != 0) {
        const float wave = step_ * last_ - before_;
        before_ = last_;
        last_ = wave;
        const float rise = std::min(1.0F, static_cast<float>(at_) / attack);
        const float left = static_cast<float>(length_ - at_) / static_cast<float>(length_);
        out[done++] =
            static_cast<std::int16_t>(static_cast<float>(peak) * wave * rise * left * left);
        if (++at_ == length_) {
            ++note_;
            begin();
        }
    }
    return done;
}

} // namespace mikrobi::cues
