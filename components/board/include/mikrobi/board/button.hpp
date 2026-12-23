#ifndef MIKROBI_BOARD_BUTTON_HPP
#define MIKROBI_BOARD_BUTTON_HPP

#include "mikrobi/hal/buttons.hpp"

#include <cstdint>
#include <optional>

namespace mikrobi::board {

struct Edge {
    hal::ButtonEdge edge{};
    // When the contact took the level that then stayed, not when that was certain.
    hal::MonotonicTime at{};
    // The button was already down at the first sample, so nobody saw it go down.
    bool held_at_boot{};
};

// Turns samples of one button into edges. A level counts after it was the same in all samples of
// `stable_us`. Presses and releases alternate and a press comes first.
class Debouncer {
  public:
    explicit Debouncer(std::uint32_t stable_us) noexcept : stable_us_(stable_us) {}
    // Times come from one monotonic clock and never go back.
    std::optional<Edge> sample(bool down, hal::MonotonicTime now) noexcept;

  private:
    std::uint32_t stable_us_;
    hal::MonotonicTime since_{};
    bool started_{};
    bool raw_{};
    bool reported_{};
    bool held_{};
};

} // namespace mikrobi::board

#endif
