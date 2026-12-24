#ifndef MIKROBI_APP_FACE_HPP
#define MIKROBI_APP_FACE_HPP

#include "mikrobi/tools/tuning.hpp"
#include "mikrobi/ui/look.hpp"

#include <cstdint>
#include <string_view>

namespace mikrobi::app {

enum class Expression : std::uint8_t {
    neutral,
    attention, // A press or wake was taken, the capture is not open yet.
    listening,
    thinking,
    buffering,
    speaking,
    sleeping,
    error,
};
// The name of its event, with the prefix eyes_. Only in the sim, which records it.
const char *name(Expression expression) noexcept;

// What the robot needs from a renderer. Owner context only.
class Face {
  public:
    virtual ~Face() = default;
    // The latest call wins. The caption is borrowed for the call and may be empty.
    virtual void show(Expression expression, std::string_view caption) noexcept = 0;
    // How loud the robot speaks at this moment, see audio::loudness. The mouth follows it.
    virtual void sound(std::uint8_t loudness) noexcept = 0;
    // Another look, from the next frame on.
    virtual void dress(const ui::Style &style) noexcept = 0;
    // Bounded: at most one strip per call.
    virtual void poll() noexcept = 0;
    // Draw nothing more. Poll until it returns true, then the display port is unused.
    virtual bool close() noexcept = 0;
};

// A style as the value of its knob, where zero would mean that the robot has no choice.
template <typename Kind> constexpr std::uint16_t number(Kind kind) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(kind) + 1U);
}
// Gives the face the look that somebody wants. Whoever owns the face calls it before each poll.
void dress(Face &face, tools::Tuning &tuning) noexcept;

} // namespace mikrobi::app

#endif
