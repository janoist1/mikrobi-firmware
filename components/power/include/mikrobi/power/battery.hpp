#ifndef MIKROBI_POWER_BATTERY_HPP
#define MIKROBI_POWER_BATTERY_HPP

#include <cstdint>
#include <optional>

namespace mikrobi::power {

// Two calibrated voltages at the pins of the chip.
struct Sample {
    std::uint16_t battery_mv{};   // Behind a divider by two.
    std::uint16_t reference_mv{}; // 1.27 V on battery and clearly more with external power.
};

// What measures them. A short call without a wait.
class Supply {
  public:
    virtual ~Supply() = default;
    virtual bool read(Sample &sample) noexcept = 0;
};

struct Charge {
    std::uint8_t percent{};
    std::uint16_t millivolts{}; // Of the cell, smoothed.
    bool external{};            // The cable supplies the robot. A full battery looks the same.
    bool low{};                 // On battery, up to 15 %. Over at 20 % or with the cable.
};

// The state of the battery from regular samples. A sample that no lithium cell can give changes
// nothing, so without a battery circuit there is no state at all.
class Battery {
  public:
    static constexpr std::uint64_t sample_us = 2'000'000; // Smooths over about half a minute.

    // Whether the sample counts.
    bool add(const Sample &sample) noexcept;
    // For samples that stay away. The next one starts afresh, but low lasts until its own end.
    void forget() noexcept { charge_.reset(); }
    const std::optional<Charge> &charge() const noexcept { return charge_; }

  private:
    std::optional<Charge> charge_{};
    bool low_ = false;
    std::uint32_t sixteenths_ = 0; // The smoothed voltage of the cell in 1/16 mV.
};

} // namespace mikrobi::power

#endif
