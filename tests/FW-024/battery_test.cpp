#include <doctest.h>

#include "mikrobi/power/battery.hpp"

using namespace mikrobi::power;

namespace {
constexpr std::uint16_t reference = 1270;
constexpr std::uint16_t cable = 2400;

// The cell voltage, as the converter sees it behind the divider.
void feed(Battery &battery, int cell_mv, std::uint16_t reference_mv, int samples = 1) {
    for (int i = 0; i < samples; ++i) {
        battery.add({static_cast<std::uint16_t>(cell_mv / 2), reference_mv});
    }
}
Charge first(int cell_mv, std::uint16_t reference_mv = reference) {
    Battery battery;
    feed(battery, cell_mv, reference_mv);
    REQUIRE(battery.charge());
    return *battery.charge();
}
} // namespace

TEST_CASE("the first sample gives a level between empty and full") {
    CHECK(first(3300).percent == 0);
    CHECK(first(3400).percent == 0);
    CHECK(first(3730).percent == 20);
    CHECK(first(3830).percent == 50);
    CHECK(first(4150).percent == 100);
    CHECK(first(4240).percent == 100);
    CHECK(first(3830).millivolts == 3830);
    CHECK_FALSE(first(3830).external);
}

TEST_CASE("on battery the reference takes the error of the converter out") {
    Battery battery;
    battery.add({static_cast<std::uint16_t>(1915 * 11 / 10), 1270 * 11 / 10}); // Reads 10 % more.
    REQUIRE(battery.charge());
    CHECK(battery.charge()->percent >= 48);
    CHECK(battery.charge()->percent <= 50);
}

TEST_CASE("a sample that no cell can give changes nothing") {
    Battery battery;
    feed(battery, 0, reference);
    feed(battery, 5200, reference);
    feed(battery, 3800, 0);
    CHECK_FALSE(battery.charge());
    feed(battery, 3830, reference);
    feed(battery, 0, 0, 100);
    feed(battery, 0, cable, 100);
    REQUIRE(battery.charge());
    CHECK(battery.charge()->percent == 50);
    CHECK_FALSE(battery.charge()->external);
}

TEST_CASE("a dip under load hardly moves the level and a lasting one does") {
    Battery battery;
    feed(battery, 3870, reference, 50);
    feed(battery, 3700, reference);
    CHECK(battery.charge()->percent >= 56);
    feed(battery, 3700, reference, 100);
    CHECK(battery.charge()->percent <= 14);
}

TEST_CASE("noise around one voltage does not make the level flicker") {
    Battery battery;
    feed(battery, 3830, reference, 50);
    const int before = battery.charge()->percent;
    for (int i = 0; i < 200; ++i) {
        feed(battery, i % 2 == 0 ? 3834 : 3826, reference);
        CHECK(battery.charge()->percent == before);
    }
}

TEST_CASE("the cable shows at once and a noisy reference does not switch back and forth") {
    Battery battery;
    feed(battery, 3700, reference, 50);
    feed(battery, 3900, 1590);
    CHECK_FALSE(battery.charge()->external);
    feed(battery, 4000, cable);
    CHECK(battery.charge()->external);
    CHECK(battery.charge()->millivolts == 4000); // Not smoothed with what was before.
    feed(battery, 4000, 1460);
    CHECK(battery.charge()->external);
    feed(battery, 3800, reference);
    CHECK_FALSE(battery.charge()->external);
    CHECK(battery.charge()->millivolts == 3800);
}

TEST_CASE("low begins at 15 percent and ends at 20 or with the cable") {
    CHECK(first(3710).low);       // 15 %.
    CHECK_FALSE(first(3714).low); // 16 %.
    CHECK_FALSE(first(3500, cable).low);

    Battery battery;
    feed(battery, 3700, reference, 50);
    CHECK(battery.charge()->low);
    feed(battery, 3726, reference, 100);
    CHECK(battery.charge()->percent > 15);
    CHECK(battery.charge()->low);
    feed(battery, 3740, reference, 100);
    CHECK_FALSE(battery.charge()->low);

    feed(battery, 3600, reference, 100);
    CHECK(battery.charge()->low);
    feed(battery, 3700, cable);
    CHECK_FALSE(battery.charge()->low);
}
