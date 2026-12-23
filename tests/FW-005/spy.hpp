#ifndef MIKROBI_TESTS_FW005_SPY_HPP
#define MIKROBI_TESTS_FW005_SPY_HPP

#include "mikrobi/board/panel.hpp"
#include "mikrobi/board/synthetic.hpp"
#include "mikrobi/board/t25s.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace mikrobi::test {
using hal::Status;

constexpr board::PanelShape t25s_shape{
    board::t25s::display::native_width, board::t25s::display::native_height,
    board::t25s::display::swap_xy, board::t25s::display::mirror_x, board::t25s::display::mirror_y};
constexpr board::PanelShape synthetic_shape{
    board::synthetic::display::native_width, board::synthetic::display::native_height,
    board::synthetic::display::swap_xy, board::synthetic::display::mirror_x,
    board::synthetic::display::mirror_y};

// Invented values. The real table is target data.
constexpr std::uint8_t tuning_data[]{0x12, 0x34};
constexpr board::TuningCommand tuning_commands[]{{0xf1, 2, tuning_data}, {0xf2, 0, nullptr}};
constexpr board::Tuning tuning{tuning_commands, 2};

// Records every call, fails the call that a test names, and models the panel memory: which pixel
// of the 240 x 320 controller memory each transferred byte pair lands in.
class Spy : public board::Driver {
  public:
    static constexpr int columns = 240;
    static constexpr int rows = 320;
    static constexpr std::uint32_t untouched = 0xffffffff;

    std::vector<std::string> log;
    int fail_at = -1; // Index into the log.
    bool stuck{};     // Transfers never end.
    bool down{};
    std::uint64_t time = 1000;
    std::uint32_t transfer_us = 250;
    std::vector<std::uint32_t> memory = std::vector<std::uint32_t>(columns * rows, untouched);
    std::vector<std::pair<const std::uint8_t *, std::size_t>> transfers;

    Status set_rail(bool on) noexcept override { return call(on ? "rail on" : "rail off"); }
    Status set_backlight(std::uint8_t percent) noexcept override {
        return call("light " + std::to_string(percent));
    }
    Status open(board::Part part) noexcept override { return call("open " + name(part)); }
    void close(board::Part part) noexcept override {
        call("close " + name(part));
        if (part == board::Part::panel && sending()) {
            log.push_back("blocked"); // The real one would not return.
        }
    }
    bool button_down() noexcept override { return down; }

    Status command(std::uint8_t code, const std::uint8_t *data,
                   std::size_t bytes) noexcept override {
        std::string text = hex(code);
        for (std::size_t i = 0; i < bytes; ++i) {
            text += " " + hex(data[i]);
        }
        const auto status = call(text);
        if (status == Status::ok && bytes == 4) {
            auto &range = code == 0x2a ? column_range_ : page_range_;
            range = {data[0] << 8 | data[1], data[2] << 8 | data[3]};
        } else if (status == Status::ok && code == 0x36) {
            mode_ = data[0];
        }
        return status;
    }

    Status send(std::uint8_t code, const std::uint8_t *pixels,
                std::size_t bytes) noexcept override {
        const auto status = call("send " + hex(code) + " " + std::to_string(bytes));
        if (status == Status::ok) {
            store(pixels, bytes);
            transfers.emplace_back(pixels, bytes);
            done_at_ = time + transfer_us;
        }
        return status;
    }
    bool sending() noexcept override { return done_at_ != 0 && (stuck || time < done_at_); }

    bool lock_i2c(std::uint32_t) noexcept override { return call("lock") == Status::ok; }
    void unlock_i2c() noexcept override { call("unlock"); }
    Status transfer_i2c(std::uint8_t address, const std::uint8_t *, std::size_t out_bytes,
                        std::uint8_t *, std::size_t in_bytes,
                        std::uint32_t timeout_us) noexcept override {
        return call("i2c " + hex(address) + " " + std::to_string(out_bytes) + " " +
                    std::to_string(in_bytes) + " " + std::to_string(timeout_us));
    }

    hal::MonotonicTime now() noexcept override { return {time}; }
    void wait_us(std::uint32_t us) noexcept override {
        time += us;
        if (us >= 1000) {
            log.push_back("wait " + std::to_string(us));
        }
    }

    std::uint32_t pixel(int column, int row) const {
        return memory[static_cast<std::size_t>(row * columns + column)];
    }
    int written() const {
        return static_cast<int>(memory.size()) -
               static_cast<int>(std::count(memory.begin(), memory.end(), untouched));
    }

    // The address mode of the controller: exchange first, then the reversed directions.
    std::pair<int, int> native(int column, int page) const {
        if ((mode_ & 0x20) != 0) {
            std::swap(column, page);
        }
        return {(mode_ & 0x40) != 0 ? columns - 1 - column : column,
                (mode_ & 0x80) != 0 ? rows - 1 - page : page};
    }

    bool overflowed{}; // Pixels outside the window or the memory.

  private:
    Status call(std::string text) {
        log.push_back(std::move(text));
        return static_cast<int>(log.size()) - 1 == fail_at ? Status::io_error : Status::ok;
    }
    static std::string name(board::Part part) {
        switch (part) {
        case board::Part::button:
            return "button";
        case board::Part::i2c:
            return "i2c";
        case board::Part::panel:
            return "panel";
        }
        return "?";
    }
    static std::string hex(unsigned value) {
        std::array<char, 8> text{};
        std::snprintf(text.data(), text.size(), "%02x", value);
        return text.data();
    }
    void store(const std::uint8_t *bytes, std::size_t count) {
        auto column = column_range_.first;
        auto page = page_range_.first;
        for (std::size_t i = 0; i + 1 < count; i += 2) {
            const auto [x, y] = native(column, page);
            if (page > page_range_.second || x < 0 || x >= columns || y < 0 || y >= rows) {
                overflowed = true;
                return;
            }
            // The panel takes the high byte first.
            memory[static_cast<std::size_t>(y * columns + x)] =
                static_cast<std::uint32_t>(bytes[i] << 8 | bytes[i + 1]);
            if (++column > column_range_.second) {
                column = column_range_.first;
                ++page;
            }
        }
    }

    std::pair<int, int> column_range_{0, columns - 1};
    std::pair<int, int> page_range_{0, rows - 1};
    unsigned mode_{};
    std::uint64_t done_at_{};
};

} // namespace mikrobi::test

#endif
