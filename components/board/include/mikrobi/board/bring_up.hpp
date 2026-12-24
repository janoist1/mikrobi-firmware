#ifndef MIKROBI_BOARD_BRING_UP_HPP
#define MIKROBI_BOARD_BRING_UP_HPP

#include "mikrobi/board/button.hpp"
#include "mikrobi/board/driver.hpp"
#include "mikrobi/board/panel.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace mikrobi::board {

// In the order in which they run. The step that failed is the error.
enum class Step : std::uint8_t {
    rail_off,       // The amplifier has no enable of its own, so its supply goes first.
    backlight_dark, // The panel shows old or random memory until the first frame.
    button,         // Early, to see a button that is held at boot.
    rail_on,        // Nothing drives the codec or its data lines yet.
    i2c,            // After the rail, or the pull-ups would feed the codec through its inputs.
    panel_bus,
    panel_init,
    first_frame,
    backlight_on,
    done,
};

struct Outcome {
    Step step{};
    hal::Status status{};
    constexpr bool ok() const noexcept { return step == Step::done; }
};

// Draws `rows` full rows of the image from row `y`, as tightly packed native RGB565.
struct Painter {
    void *context;
    void (*paint)(void *context, std::uint16_t *pixels, std::uint16_t y,
                  std::uint16_t rows) noexcept;
};

// Scratch memory for the first frame, at least one row. It is free again after `start`.
struct Canvas {
    std::uint16_t *pixels;
    std::size_t count;
};

struct Markers {
    // The first full frame is in the panel and the backlight is on. Nobody saw it.
    std::optional<hal::MonotonicTime> first_display;
    // The first press.
    std::optional<Edge> button;
};

// Brings the board to a lit first picture, without network, camera or codec. For one task.
class BringUp {
  public:
    BringUp(Driver &driver, Panel &panel) noexcept : driver_(driver), panel_(panel) {}
    BringUp(const BringUp &) = delete;
    BringUp &operator=(const BringUp &) = delete;

    // Blocks until done, about 0.3 s. On a failure everything is undone: backlight dark, rail off,
    // parts closed, the panel last. Then it may be tried again. Call it no more after a success.
    // If a pixel transfer never ends, closing the panel may block, and this never returns.
    // The button is sampled once in here, so a tap that ends before the return is lost.
    Outcome start(Painter painter, Canvas canvas) noexcept;
    // After a successful start, every 10 ms or so.
    std::optional<Edge> poll_button() noexcept;
    // The backlight in percent, after a successful start.
    hal::Status set_light(std::uint8_t percent) noexcept;
    const Markers &markers() const noexcept { return markers_; }

  private:
    hal::Status run(Step step, Painter painter, Canvas canvas) noexcept;
    hal::Status draw(Painter painter, Canvas canvas) noexcept;
    void undo(Step failed) noexcept;

    static constexpr std::uint32_t debounce_us = 30'000;

    Driver &driver_;
    Panel &panel_;
    Debouncer button_{debounce_us};
    Markers markers_{};
    bool running_{};
};

} // namespace mikrobi::board

#endif
