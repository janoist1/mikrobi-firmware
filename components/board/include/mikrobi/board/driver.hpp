#ifndef MIKROBI_BOARD_DRIVER_HPP
#define MIKROBI_BOARD_DRIVER_HPP

#include "mikrobi/hal/types.hpp"

#include <cstddef>
#include <cstdint>

namespace mikrobi::board {

enum class Part : std::uint8_t { button, i2c, panel };

// What the bring-up needs from the chip. The implementation knows the pins and their polarity, so
// every level here is logical. It holds no order, no timing and no decision: those are tested on
// the host. One task calls everything except the three I2C calls.
class Driver {
  public:
    virtual ~Driver() = default;

    // The first call claims the pin without a pulse of the other level. After an error the level
    // is unknown. Nothing ever releases these two pins, because a floating one is not off.
    virtual hal::Status set_rail(bool on) noexcept = 0;
    virtual hal::Status set_backlight(std::uint8_t percent) noexcept = 0;

    // Open takes the whole part or, on an error, nothing. Close follows a successful open only.
    // Closing the panel waits, without a limit, until the driver has stopped reading pixels.
    // Closing I2C also takes the pull-ups off, which would feed devices without supply.
    virtual hal::Status open(Part part) noexcept = 0;
    virtual void close(Part part) noexcept = 0;

    virtual bool button_down() noexcept = 0;

    // Sends a panel command and returns once `data` is no longer needed.
    virtual hal::Status command(std::uint8_t code, const std::uint8_t *data,
                                std::size_t bytes) noexcept = 0;
    // Starts a command that is followed by pixels in panel byte order. After ok, the driver reads
    // them until `sending` is false. After an error it does not read them.
    virtual hal::Status send(std::uint8_t code, const std::uint8_t *pixels,
                             std::size_t bytes) noexcept = 0;
    virtual bool sending() noexcept = 0;

    // Any task may call these. Only the holder of the lock may transfer or unlock. A transfer
    // writes first, then reads after a repeated start. Either half may be empty. A transfer that
    // ran into its limit may report io_error.
    virtual bool lock_i2c(std::uint32_t timeout_us) noexcept = 0;
    virtual void unlock_i2c() noexcept = 0;
    virtual hal::Status transfer_i2c(std::uint8_t address, const std::uint8_t *out,
                                     std::size_t out_bytes, std::uint8_t *in, std::size_t in_bytes,
                                     std::uint32_t timeout_us) noexcept = 0;

    // 64-bit microseconds since boot. They do not wrap.
    virtual hal::MonotonicTime now() noexcept = 0;
    // Waits at least this long.
    virtual void wait_us(std::uint32_t us) noexcept = 0;
};

} // namespace mikrobi::board

#endif
