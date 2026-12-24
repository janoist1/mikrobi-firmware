#include "mikrobi/board/bring_up.hpp"

#include "mikrobi/contract/contract.hpp"

#include <algorithm>

namespace mikrobi::board {
using hal::Status;

namespace {
// A frame takes some 30 ms on the wire.
constexpr std::uint32_t frame_limit_us = 500'000;
constexpr std::uint32_t transfer_poll_us = 100;
constexpr std::uint8_t full_light = 100;
} // namespace

Outcome BringUp::start(Painter painter, Canvas canvas) noexcept {
    MIKROBI_REQUIRE(!running_ && painter.paint != nullptr);
    for (auto step = Step::rail_off; step != Step::done;
         step = static_cast<Step>(static_cast<std::uint8_t>(step) + 1)) {
        const auto status = run(step, painter, canvas);
        if (status != Status::ok) {
            undo(step);
            return {step, status};
        }
    }
    markers_.first_display = driver_.now();
    running_ = true;
    return {Step::done, Status::ok};
}

Status BringUp::run(Step step, Painter painter, Canvas canvas) noexcept {
    switch (step) {
    case Step::rail_off:
        return driver_.set_rail(false);
    case Step::backlight_dark:
        return driver_.set_backlight(0);
    case Step::button: {
        const auto status = driver_.open(Part::button);
        if (status == Status::ok) {
            button_ = Debouncer{debounce_us};
            button_.sample(driver_.button_down(), driver_.now());
        }
        return status;
    }
    case Step::rail_on:
        return driver_.set_rail(true);
    case Step::i2c:
        return driver_.open(Part::i2c);
    case Step::panel_bus:
        return driver_.open(Part::panel);
    case Step::panel_init:
        return panel_.init();
    case Step::first_frame:
        return draw(painter, canvas);
    case Step::backlight_on:
        return driver_.set_backlight(full_light);
    case Step::done:
        break;
    }
    return Status::invalid;
}

Status BringUp::draw(Painter painter, Canvas canvas) noexcept {
    const auto width = panel_.shape().width();
    const auto height = panel_.shape().height();
    if (canvas.pixels == nullptr || canvas.count < width) {
        return Status::invalid;
    }
    const hal::Deadline deadline{{driver_.now().us + frame_limit_us}};
    std::uint16_t rows{};
    for (std::uint16_t y = 0; y < height; y = static_cast<std::uint16_t>(y + rows)) {
        rows = static_cast<std::uint16_t>(std::min<std::size_t>(height - y, canvas.count / width));
        painter.paint(painter.context, canvas.pixels, y, rows);
        const std::uint32_t stride = 2U * width;
        const hal::DisplayStrip strip{{{}, stride * rows}, 0, y, width, rows, stride};
        auto status = panel_.begin(strip, reinterpret_cast<const std::byte *>(canvas.pixels));
        if (status == Status::ok) {
            while ((status = panel_.poll()) == Status::busy) {
                if (deadline.expired(driver_.now())) {
                    panel_.cancel();
                    return Status::timed_out;
                }
                driver_.wait_us(transfer_poll_us);
            }
        }
        if (status != Status::ok) {
            return status;
        }
    }
    return Status::ok;
}

// Reverse order, but the panel comes last: its close can block for good behind a transfer that
// never ends, and by then everything else has to be off. A failed open left nothing to close. A
// failed output has an unknown level, so it is switched off as well. Nothing is left to try if that
// fails.
void BringUp::undo(Step failed) noexcept {
    if (failed >= Step::backlight_on) {
        driver_.set_backlight(0);
    }
    if (failed > Step::i2c) {
        driver_.close(Part::i2c);
    }
    if (failed >= Step::rail_on) {
        driver_.set_rail(false);
    }
    if (failed > Step::button) {
        driver_.close(Part::button);
    }
    if (failed > Step::panel_bus) {
        driver_.close(Part::panel);
    }
}

Status BringUp::set_light(std::uint8_t percent) noexcept {
    return running_ ? driver_.set_backlight(percent) : Status::unavailable;
}

std::optional<Edge> BringUp::poll_button() noexcept {
    if (!running_) {
        return std::nullopt;
    }
    const auto edge = button_.sample(driver_.button_down(), driver_.now());
    if (edge && edge->edge == hal::ButtonEdge::pressed && !markers_.button) {
        markers_.button = edge;
    }
    return edge;
}

} // namespace mikrobi::board
