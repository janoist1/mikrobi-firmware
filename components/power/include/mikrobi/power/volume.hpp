#ifndef MIKROBI_POWER_VOLUME_HPP
#define MIKROBI_POWER_VOLUME_HPP

#include <algorithm>
#include <cstdint>
#include <optional>

#include "mikrobi/hal/types.hpp"

namespace mikrobi::power {

// In percent. The button does not go below the softest, or somebody would take the robot for
// broken.
inline constexpr std::uint8_t softest = 10;
inline constexpr std::uint8_t loudest = 100;
inline constexpr std::uint8_t volume_step = 10;

// In half dB below full scale: 0.4 dB for each percent, so 50 % is -20 dB, which was the fixed
// volume of the first trials.
constexpr std::uint8_t attenuation(std::uint8_t percent) noexcept {
    return static_cast<std::uint8_t>((100 - std::min<int>(percent, 100)) * 4 / 5);
}

// One button for two things, because the board has no volume keys. A tap talks. A hold turns the
// volume, one step at once and one more every 350 ms, and the next hold goes the other way. At an
// end it stays there until the button is released.
class TalkButton {
  public:
    static constexpr std::uint64_t hold_us = 700'000;
    static constexpr std::uint64_t repeat_us = 350'000;

    void press(hal::MonotonicTime at) noexcept;
    // True for a tap. A release without a press is none.
    bool release(hal::MonotonicTime at) noexcept;
    // The volume after the step that is due now. It is the same as before at an end.
    std::optional<std::uint8_t> turn(std::uint8_t volume, hal::MonotonicTime now) noexcept;

  private:
    bool down_ = false;
    bool turned_ = false; // During this press.
    bool louder_ = false; // The way of the last hold.
    hal::MonotonicTime since_{};
    std::uint64_t due_us_ = 0;
};

} // namespace mikrobi::power

#endif
