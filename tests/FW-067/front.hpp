#ifndef MIKROBI_TESTS_FW067_FRONT_HPP
#define MIKROBI_TESTS_FW067_FRONT_HPP

#include <doctest.h>

#include <array>
#include <optional>

#include "FW-005/spy.hpp"
#include "mikrobi/ports/board_clock.hpp"
#include "mikrobi/ports/robot.hpp"

namespace mikrobi::test {

// Volts as a test sets them. No battery circuit at first.
struct ToldSupply final : power::Supply {
    bool read(power::Sample &sample) noexcept override {
        ++reads;
        sample = says;
        return works;
    }
    void cell(int millivolts, bool cable = false) {
        works = true;
        says = {static_cast<std::uint16_t>(millivolts / 2),
                static_cast<std::uint16_t>(cable ? 2400 : 1270)};
    }
    power::Sample says{};
    bool works = false;
    int reads = 0;
};

// Remembers the volume registers and the light, which the log of the spy only names.
struct House final : Spy {
    Status transfer_i2c(std::uint8_t address, const std::uint8_t *out, std::size_t out_bytes,
                        std::uint8_t *in, std::size_t in_bytes,
                        std::uint32_t timeout_us) noexcept override {
        writes_i2c += in_bytes == 0 ? 1 : 0;
        const bool right_side = out_bytes == 2 && out[0] == 0x1b;
        if (codec_dead || (right_side && right_failures > 0)) {
            right_failures -= right_side && right_failures > 0 ? 1 : 0;
            return Status::io_error;
        }
        if (out_bytes == 2 && out[0] == 0x1a) {
            left = out[1];
        }
        if (right_side) {
            right = out[1];
        }
        return Spy::transfer_i2c(address, out, out_bytes, in, in_bytes, timeout_us);
    }
    Status set_backlight(std::uint8_t percent) noexcept override {
        light = percent;
        return Spy::set_backlight(percent);
    }
    int left = -1;
    int right = -1;
    int right_failures = 0; // So many writes of the right side fail, after the left one worked.
    int light = -1;
    int writes_i2c = 0;
    bool codec_dead = false;
};

struct Front {
    explicit Front(ports::Shared *with = nullptr, audio::driver::Es8388 *chip = nullptr)
        : shared(with != nullptr ? *with : own) {
        const board::Painter painter{
            nullptr, [](void *, std::uint16_t *, std::uint16_t, std::uint16_t) noexcept {}};
        REQUIRE(board.start(painter, {pool[0].data(), pool[0].size()}).ok());
        shared.sound = ports::Shared::Sound::running;
        part.emplace(ports::FrontPart::Board{board, panel, chip != nullptr ? *chip : codec, supply},
                     clock, pool, 1, shared);
    }
    ~Front() {
        for (int i = 0; i < 100 && !part->close(); ++i) {
            house.time += 2000;
        }
        CHECK(part->close());
        CHECK_FALSE(house.overflowed);
    }
    void run(int ms) {
        for (int i = 0; i < ms; i += 2) {
            house.time += 2000;
            part->poll();
        }
    }
    // As the task does it, so that minutes stay cheap.
    void idle(int ms) {
        for (int i = 0; i < ms; i += 10) {
            house.time += 10'000;
            part->poll();
        }
    }
    void press(int ms) {
        house.down = true;
        run(ms);
        house.down = false;
        run(50);
    }
    // Pixels that are not black between two rows and columns of the image.
    int lit(int from_x, int to_x, int from_y, int to_y) const {
        int count = 0;
        for (int y = from_y; y < to_y; ++y) {
            for (int x = from_x; x < to_x; ++x) {
                const auto [column, row] = house.native(x, y);
                count += house.pixel(column, row) != 0 ? 1 : 0;
            }
        }
        return count;
    }
    bool words() const { return lit(0, 296, 180, 212) != 0; } // The caption.
    bool line() const { return lit(0, 296, 214, 240) != 0; }  // The information line.
    bool gauge() const { return lit(264, 296, 0, 26) != 0; }  // The battery.

    House house;
    std::array<std::uint8_t, 4096> wire{};
    ui::StripPool pool{};
    board::Panel panel{house, t25s_shape, tuning, {wire.data(), wire.size()}};
    board::BringUp board{house, panel};
    board::I2cBus bus{house};
    audio::driver::Es8388 codec{bus, 0x10};
    ToldSupply supply;
    ports::BoardClock clock{house};
    ports::Shared own;
    ports::Shared &shared;
    std::optional<ports::FrontPart> part;
};

} // namespace mikrobi::test

#endif
