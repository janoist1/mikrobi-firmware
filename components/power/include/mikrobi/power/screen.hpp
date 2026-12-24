#ifndef MIKROBI_POWER_SCREEN_HPP
#define MIKROBI_POWER_SCREEN_HPP

#include <cstdint>

#include "mikrobi/hal/types.hpp"

namespace mikrobi::power {

enum class Light : std::uint8_t { on, dim, off };

// The backlight in percent.
constexpr std::uint8_t brightness(Light light) noexcept {
    return light == Light::on ? 100 : light == Light::dim ? 20 : 0;
}

// How long the screen stays lit after the last thing that concerned a person. It dims half a minute
// before it goes dark. Nothing else sleeps with it: the radio and the microphone stay on.
class Screen {
  public:
    static constexpr std::uint64_t dark_after_us = 300'000'000;
    static constexpr std::uint64_t dim_after_us = dark_after_us - 30'000'000;

    explicit Screen(hal::MonotonicTime now) noexcept : last_(now) {}
    void touch(hal::MonotonicTime now) noexcept { last_ = now; }
    Light light(hal::MonotonicTime now) const noexcept {
        const auto idle = now.us - last_.us;
        return idle >= dark_after_us ? Light::off : idle >= dim_after_us ? Light::dim : Light::on;
    }

  private:
    hal::MonotonicTime last_;
};

} // namespace mikrobi::power

#endif
