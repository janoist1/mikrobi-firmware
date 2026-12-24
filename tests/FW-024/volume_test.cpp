#include <doctest.h>

#include <vector>

#include "mikrobi/power/screen.hpp"
#include "mikrobi/power/volume.hpp"

using namespace mikrobi::power;
using mikrobi::hal::MonotonicTime;

namespace {
constexpr MonotonicTime ms(std::uint64_t value) { return {value * 1000}; }

// Holds the button for this long and polls every 2 ms. Every volume it passes.
std::vector<int> hold(TalkButton &button, std::uint8_t &volume, std::uint64_t from,
                      std::uint64_t length) {
    std::vector<int> steps;
    button.press(ms(from));
    for (auto now = from; now < from + length; now += 2) {
        if (const auto next = button.turn(volume, ms(now))) {
            volume = *next;
            steps.push_back(volume);
        }
    }
    CHECK_FALSE(button.release(ms(from + length)));
    return steps;
}
} // namespace

TEST_CASE("the volume is a level in half dB and never louder than full scale") {
    CHECK(attenuation(100) == 0);
    CHECK(attenuation(255) == 0);
    CHECK(attenuation(50) == 40);
    CHECK(attenuation(softest) == 72);
    CHECK(attenuation(0) == 80);
    for (int percent = 1; percent <= 100; ++percent) {
        CHECK(attenuation(static_cast<std::uint8_t>(percent)) <=
              attenuation(static_cast<std::uint8_t>(percent - 1)));
    }
}

TEST_CASE("a tap talks and leaves the volume alone") {
    TalkButton button;
    CHECK_FALSE(button.release(ms(1))); // It was down at the boot.
    button.press(ms(10));
    CHECK_FALSE(button.turn(50, ms(709)));
    CHECK(button.release(ms(709)));
    CHECK_FALSE(button.release(ms(710)));
    CHECK_FALSE(button.turn(50, ms(5000)));
}

TEST_CASE("a hold is no tap even if nobody polled in between") {
    TalkButton button;
    button.press(ms(10));
    CHECK_FALSE(button.release(ms(710)));
}

TEST_CASE("each hold turns the volume the other way") {
    TalkButton button;
    std::uint8_t volume = 50;
    CHECK(hold(button, volume, 1000, 1500) == std::vector<int>{60, 70, 80});
    CHECK(hold(button, volume, 5000, 720) == std::vector<int>{70});
    CHECK(hold(button, volume, 9000, 720) == std::vector<int>{80});
}

TEST_CASE("the volume stops at both ends and the next hold leaves them") {
    TalkButton button;
    std::uint8_t volume = 85;
    CHECK(hold(button, volume, 1000, 1500) == std::vector<int>{95, 100, 100});
    CHECK(hold(button, volume, 5000, 720) == std::vector<int>{90});
    CHECK(hold(button, volume, 9000, 1100) == std::vector<int>{100, 100});
    volume = 15;
    CHECK(hold(button, volume, 20'000, 1100) == std::vector<int>{10, 10});
    CHECK(hold(button, volume, 25'000, 720) == std::vector<int>{20});
}

TEST_CASE("the screen dims before five idle minutes and is dark after them") {
    constexpr std::uint64_t minute = 60'000;
    Screen screen(ms(1000));
    CHECK(screen.light(ms(1000)) == Light::on);
    CHECK(screen.light(ms(1000 + 4 * minute + 29'999)) == Light::on);
    CHECK(screen.light(ms(1000 + 4 * minute + 30'000)) == Light::dim);
    CHECK(screen.light(ms(1000 + 5 * minute - 1)) == Light::dim);
    CHECK(screen.light(ms(1000 + 5 * minute)) == Light::off);
    CHECK(screen.light(ms(500 * minute)) == Light::off);
    screen.touch(ms(500 * minute));
    CHECK(screen.light(ms(500 * minute)) == Light::on);
    CHECK(brightness(Light::on) == 100);
    CHECK(brightness(Light::dim) > 0);
    CHECK(brightness(Light::off) == 0);
}
