#ifndef MIKROBI_PORTS_BOARD_CLOCK_HPP
#define MIKROBI_PORTS_BOARD_CLOCK_HPP

#include "mikrobi/board/driver.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

namespace mikrobi::ports {

// Time since the boot. Any task may read it.
class BoardClock final : public hal::MonotonicClock {
  public:
    explicit BoardClock(board::Driver &driver) noexcept : driver_(driver) {}
    hal::MonotonicTime now() const noexcept override { return driver_.now(); }

  private:
    board::Driver &driver_;
};

} // namespace mikrobi::ports

#endif
