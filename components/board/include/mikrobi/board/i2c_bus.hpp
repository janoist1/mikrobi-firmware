#ifndef MIKROBI_BOARD_I2C_BUS_HPP
#define MIKROBI_BOARD_I2C_BUS_HPP

#include "mikrobi/board/driver.hpp"

#include <cstddef>
#include <cstdint>

namespace mikrobi::board {

// The one bus of codec and camera, for any task. One transfer runs at a time. A device that needs
// a stop between write and read uses two transfers. Transfers to the other device may come between.
class I2cBus {
  public:
    explicit I2cBus(Driver &driver) noexcept : driver_(driver) {}

    // `timeout_us` limits the wait for the other user. What is left of it limits each wait for the
    // hardware, and a long transfer has several, so the whole call can take longer. The driver
    // rounds waits up to its ticks. An error after `timeout_us` is reported as timed_out, an
    // earlier one, such as a missing answer, as io_error. Not for an audio task.
    hal::Status transfer(std::uint8_t address, const std::uint8_t *out, std::size_t out_bytes,
                         std::uint8_t *in, std::size_t in_bytes, std::uint32_t timeout_us) noexcept;

  private:
    Driver &driver_;
};

} // namespace mikrobi::board

#endif
