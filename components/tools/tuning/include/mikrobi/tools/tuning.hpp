#ifndef MIKROBI_TOOLS_TUNING_HPP
#define MIKROBI_TOOLS_TUNING_HPP

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>

#include "mikrobi/wire/event.hpp"

namespace mikrobi::tools {

// What the owner may change in a running robot: how it hears, and what its face looks like.
enum class Knob : std::uint8_t {
    speech_gain, // Of what the server gets, on top of the amplifier of the codec.
    hold,        // How long the robot hears nothing after its own sound.
    wake_gain,   // Of what the wake models get.
    wake_a,      // The score that a phrase has to pass. Higher means fewer hits.
    wake_b,
    eyes, // From here on the face: 1 is classic and 2 modern.
    mouth,
    colors,
};
constexpr std::size_t knobs = 8;
// A look changes at once. The hearing waits until nobody talks.
constexpr bool is_look(Knob knob) noexcept { return knob >= Knob::eyes; }

struct Limits {
    wire::Text name, unit;
    std::uint16_t low{}, high{}, step{}; // Every value is a multiple of the step.
};

// In the order of Knob. Zero: this robot has no such thing.
using Values = std::array<std::uint16_t, knobs>;

// The values that somebody wants, and those in force. The session writes the first ones. Whoever
// owns the part takes them at a safe moment and says so. All of it is gone with a restart.
//
// Any task may read, and nothing waits. Keep it in internal RAM, because of the atomics.
class Tuning {
  public:
    explicit Tuning(const Values &usual) noexcept;

    // The value of this image, from the owner of the part before it takes any other. The wake
    // models bring theirs along.
    void offer(Knob knob, std::uint16_t usual) noexcept;
    // None for a value that this robot does not have.
    std::optional<Limits> limits(Knob knob) const noexcept;
    std::optional<Knob> find(wire::Text name) const noexcept;
    bool allows(Knob knob, std::uint32_t value) const noexcept;
    std::uint16_t factory(Knob knob) const noexcept { return load(factory_, knob); }

    void want(Knob knob, std::uint16_t value) noexcept; // Pre: allowed.
    void want_factory() noexcept;
    std::uint16_t wanted(Knob knob) const noexcept { return load(wanted_, knob); }

    void took(Knob knob, std::uint16_t value) noexcept;
    std::uint16_t applied(Knob knob) const noexcept { return load(applied_, knob); }
    bool settled(Knob knob) const noexcept { return wanted(knob) == applied(knob); }
    bool settled() const noexcept; // Everything wanted is in force.

    // Names the wanted values: equal ones have the same number, also after a restart.
    std::uint32_t revision() const noexcept;

  private:
    using Cells = std::array<std::atomic<std::uint16_t>, knobs>;
    static std::size_t index(Knob knob) noexcept { return static_cast<std::size_t>(knob); }
    static std::uint16_t load(const Cells &cells, Knob knob) noexcept {
        return cells[index(knob)].load(std::memory_order_relaxed);
    }

    Cells factory_{}, wanted_{}, applied_{};
};

} // namespace mikrobi::tools

#endif
