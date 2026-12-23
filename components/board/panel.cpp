#include "mikrobi/board/panel.hpp"

#include "mikrobi/contract/contract.hpp"

#include <algorithm>
#include <cstring>

namespace mikrobi::board {
using hal::Status;

namespace {
// Commands of the public MIPI display command set.
constexpr std::uint8_t soft_reset = 0x01;
constexpr std::uint8_t exit_sleep_mode = 0x11;
constexpr std::uint8_t set_display_on = 0x29;
constexpr std::uint8_t set_column_address = 0x2a;
constexpr std::uint8_t set_page_address = 0x2b;
constexpr std::uint8_t write_memory_start = 0x2c;
constexpr std::uint8_t set_address_mode = 0x36;
constexpr std::uint8_t set_pixel_format = 0x3a;

constexpr std::uint8_t rgb565 = 0x05;
constexpr std::uint8_t reverse_rows = 0x80;
constexpr std::uint8_t reverse_columns = 0x40;
constexpr std::uint8_t exchange = 0x20;

// After a restart of the chip alone the panel is still awake. Such a panel needs this long after a
// reset before it may leave sleep mode, and as long again before its supplies are stable.
constexpr std::uint32_t settle_us = 120'000;

// The controller has more rows than the glass. Reversed addressing counts from the far end of the
// memory, so the image then starts after the part that no glass covers.
constexpr std::uint16_t memory_columns = 240;
constexpr std::uint16_t memory_rows = 320;
} // namespace

Status Panel::init() noexcept {
    ready_ = false;
    if (shape_.native_width == 0 || shape_.native_height == 0 ||
        shape_.native_width > memory_columns || shape_.native_height > memory_rows) {
        return Status::unsupported;
    }
    if (wire_.data == nullptr || wire_.bytes < std::size_t{2} * shape_.width()) {
        return Status::invalid;
    }
    const auto mode = static_cast<std::uint8_t>((shape_.mirror_y ? reverse_rows : 0) |
                                                (shape_.mirror_x ? reverse_columns : 0) |
                                                (shape_.swap_xy ? exchange : 0));
    auto status = driver_.command(soft_reset, nullptr, 0);
    if (status == Status::ok) {
        driver_.wait_us(settle_us);
        status = driver_.command(exit_sleep_mode, nullptr, 0);
    }
    if (status == Status::ok) {
        driver_.wait_us(settle_us);
        status = driver_.command(set_pixel_format, &rgb565, 1);
    }
    if (status == Status::ok) {
        status = driver_.command(set_address_mode, &mode, 1);
    }
    for (std::size_t i = 0; status == Status::ok && i < tuning_.count; ++i) {
        const auto &entry = tuning_.commands[i];
        status = driver_.command(entry.code, entry.data, entry.bytes);
    }
    if (status == Status::ok) {
        status = driver_.command(set_display_on, nullptr, 0);
    }
    ready_ = status == Status::ok;
    return status;
}

Status Panel::begin(const hal::DisplayStrip &strip, const std::byte *pixels) noexcept {
    if (!ready_) {
        return Status::unavailable;
    }
    if (pixels_ != nullptr || driver_.sending()) {
        return Status::busy;
    }
    if (pixels == nullptr || !strip.valid_extent() ||
        std::uint32_t{strip.x} + strip.width > shape_.width() ||
        std::uint32_t{strip.y} + strip.height > shape_.height()) {
        return Status::invalid;
    }
    strip_ = strip;
    pixels_ = pixels;
    next_row_ = 0;
    return feed();
}

Status Panel::poll() noexcept {
    if (pixels_ == nullptr) {
        return last_;
    }
    if (driver_.sending()) {
        return Status::busy;
    }
    if (next_row_ < strip_.height) {
        const auto status = feed();
        return status == Status::ok ? Status::busy : status;
    }
    pixels_ = nullptr;
    last_ = Status::ok;
    return last_;
}

void Panel::cancel() noexcept {
    if (pixels_ != nullptr) {
        pixels_ = nullptr;
        last_ = Status::cancelled;
    }
}

// Copy the next rows in panel byte order and start their transfer.
Status Panel::feed() noexcept {
    MIKROBI_REQUIRE(pixels_ != nullptr && next_row_ < strip_.height);
    const auto row_bytes = std::size_t{2} * strip_.width;
    const auto rows = static_cast<std::uint16_t>(
        std::min<std::size_t>(strip_.height - next_row_, wire_.bytes / row_bytes));
    MIKROBI_INVARIANT(rows > 0);
    auto *to = wire_.data;
    for (std::uint16_t row = 0; row < rows; ++row) {
        const auto *from = pixels_ + std::size_t{strip_.stride_bytes} * (next_row_ + row);
        for (std::uint16_t x = 0; x < strip_.width; ++x) {
            std::uint16_t pixel{};
            std::memcpy(&pixel, from + std::size_t{2} * x, sizeof pixel);
            *to++ = static_cast<std::uint8_t>(pixel >> 8);
            *to++ = static_cast<std::uint8_t>(pixel & 0xff);
        }
    }

    const std::uint32_t rows_beyond = shape_.mirror_y ? memory_rows - shape_.native_height : 0;
    const std::uint32_t columns_beyond = shape_.mirror_x ? memory_columns - shape_.native_width : 0;
    const auto left = strip_.x + (shape_.swap_xy ? rows_beyond : columns_beyond);
    const auto top = strip_.y + next_row_ + (shape_.swap_xy ? columns_beyond : rows_beyond);
    auto status = window(set_column_address, left, strip_.width);
    if (status == Status::ok) {
        status = window(set_page_address, top, rows);
    }
    if (status == Status::ok) {
        status = driver_.send(write_memory_start, wire_.data, rows * row_bytes);
    }
    if (status != Status::ok) {
        pixels_ = nullptr;
        last_ = status;
        return status;
    }
    next_row_ = static_cast<std::uint16_t>(next_row_ + rows);
    return Status::ok;
}

Status Panel::window(std::uint8_t code, std::uint32_t first, std::uint32_t count) noexcept {
    const auto last = first + count - 1;
    const std::uint8_t range[]{
        static_cast<std::uint8_t>(first >> 8), static_cast<std::uint8_t>(first & 0xff),
        static_cast<std::uint8_t>(last >> 8), static_cast<std::uint8_t>(last & 0xff)};
    return driver_.command(code, range, sizeof range);
}

} // namespace mikrobi::board
