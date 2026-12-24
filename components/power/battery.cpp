#include "mikrobi/power/battery.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace mikrobi::power {
namespace {

// Of the board: see [battery] in its profile.
constexpr std::uint32_t divider = 2;
constexpr std::uint32_t reference_mv = 1270;
// Our own limits around that reference. The gap keeps a noisy pin from switching back and forth.
constexpr std::uint32_t external_above_mv = 1600;
constexpr std::uint32_t external_until_mv = 1450;
constexpr std::uint32_t reference_least_mv = 1100;

constexpr std::uint32_t cell_least_mv = 2500;
constexpr std::uint32_t cell_most_mv = 4500;
constexpr std::uint32_t smoothing = 16;

constexpr int low_percent = 15;
constexpr int recovered_percent = 20;
constexpr int visible_change = 2;

// A typical lithium cell under a light load. Nobody has measured the one in the robot.
struct Point {
    int millivolts;
    int percent;
};
constexpr std::array<Point, 8> curve{{{3400, 0},
                                      {3600, 5},
                                      {3690, 10},
                                      {3730, 20},
                                      {3790, 40},
                                      {3870, 60},
                                      {4020, 80},
                                      {4150, 100}}};

int percent_of(int millivolts) noexcept {
    if (millivolts <= curve.front().millivolts) {
        return curve.front().percent;
    }
    for (std::size_t i = 1; i < curve.size(); ++i) {
        const auto &from = curve[i - 1];
        const auto &to = curve[i];
        if (millivolts < to.millivolts) {
            return from.percent + (millivolts - from.millivolts) * (to.percent - from.percent) /
                                      (to.millivolts - from.millivolts);
        }
    }
    return curve.back().percent;
}

} // namespace

void Battery::add(const Sample &sample) noexcept {
    const std::uint32_t reference = sample.reference_mv;
    const bool was_external = charge_ && charge_->external;
    const bool external = reference > (was_external ? external_until_mv : external_above_mv);
    if (reference < reference_least_mv) {
        return;
    }
    // On battery the reference takes the error of the converter out.
    const auto pin = divider * sample.battery_mv;
    const auto cell = external ? pin : pin * reference_mv / reference;
    if (cell < cell_least_mv || cell > cell_most_mv) {
        return;
    }
    // The cable changes the voltage at once, so the smoothing starts afresh.
    const bool fresh = !charge_ || external != was_external;
    sixteenths_ = fresh ? cell * smoothing : sixteenths_ - sixteenths_ / smoothing + cell;
    const auto smooth = sixteenths_ / smoothing;

    auto percent = percent_of(static_cast<int>(smooth));
    if (!fresh && percent != 0 && percent != 100) {
        const int shown = charge_->percent;
        percent = std::max(percent - shown, shown - percent) < visible_change ? shown : percent;
    }
    const bool was_low = charge_ && charge_->low;
    const bool low = !external && percent <= (was_low ? recovered_percent - 1 : low_percent);
    charge_ = Charge{static_cast<std::uint8_t>(percent), static_cast<std::uint16_t>(smooth),
                     external, low};
}

} // namespace mikrobi::power
