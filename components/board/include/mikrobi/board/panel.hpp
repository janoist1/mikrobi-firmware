#ifndef MIKROBI_BOARD_PANEL_HPP
#define MIKROBI_BOARD_PANEL_HPP

#include "mikrobi/board/driver.hpp"
#include "mikrobi/hal/display.hpp"

#include <cstddef>
#include <cstdint>

namespace mikrobi::board {

// The glass and its mounting, from the board profile. The glass shows the first columns and rows
// of the controller memory.
struct PanelShape {
    std::uint16_t native_width{};
    std::uint16_t native_height{};
    bool swap_xy{};
    bool mirror_x{};
    bool mirror_y{};

    constexpr std::uint16_t width() const noexcept {
        return swap_xy ? native_height : native_width;
    }
    constexpr std::uint16_t height() const noexcept {
        return swap_xy ? native_width : native_height;
    }
};

// Analog values of one glass: voltages, line timing and gamma. They are data of the composition.
struct TuningCommand {
    std::uint8_t code;
    std::uint8_t bytes;
    const std::uint8_t *data;
};
struct Tuning {
    const TuningCommand *commands;
    std::size_t count;
};

// Memory that the driver can transfer from. It holds at least one row of the image.
struct WireBuffer {
    std::uint8_t *data;
    std::size_t bytes;
};

// JD9853 over a serial bus, for one task. FW-067 wraps it as the display port of the HAL.
class Panel {
  public:
    Panel(Driver &driver, PanelShape shape, Tuning tuning, WireBuffer wire) noexcept
        : driver_(driver), shape_(shape), tuning_(tuning), wire_(wire) {}
    Panel(const Panel &) = delete;
    Panel &operator=(const Panel &) = delete;

    // Reset and configure. Blocks for about a quarter of a second. The panel memory still has its
    // old content afterwards, so keep the backlight dark until a full frame was written.
    hal::Status init() noexcept;

    // Start to write a strip of native endian RGB565. After ok the pixels are on loan, read-only,
    // until `poll` returns anything but busy, or until `cancel`. After an error they are not.
    hal::Status begin(const hal::DisplayStrip &strip, const std::byte *pixels) noexcept;
    // Continue. Never blocks on the transfer. Busy while the strip is on its way, then its result:
    // ok means that the panel has the whole strip.
    hal::Status poll() noexcept;
    // Give the pixels back at once. The strip may be there in part. `begin` stays busy until the
    // driver has finished with the wire buffer.
    void cancel() noexcept;

    const PanelShape &shape() const noexcept { return shape_; }

  private:
    hal::Status feed() noexcept;
    hal::Status window(std::uint8_t code, std::uint32_t first, std::uint32_t count) noexcept;

    Driver &driver_;
    const PanelShape shape_;
    const Tuning tuning_;
    const WireBuffer wire_;
    hal::DisplayStrip strip_{};
    const std::byte *pixels_{};
    std::uint16_t next_row_{};
    hal::Status last_ = hal::Status::unavailable;
    bool ready_{};
};

} // namespace mikrobi::board

#endif
