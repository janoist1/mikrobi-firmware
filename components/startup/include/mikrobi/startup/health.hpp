#ifndef MIKROBI_STARTUP_HEALTH_HPP
#define MIKROBI_STARTUP_HEALTH_HPP

#include <cstdint>
#include <optional>

#include "mikrobi/hal/types.hpp"

namespace mikrobi::startup {

// What the running robot says about itself. The default is a robot that says nothing.
struct Vitals {
    bool audio{};           // Samples flow from the microphone and to the speaker right now.
    std::uint32_t faults{}; // Since the start. Any change is a fault.
    std::optional<hal::MonotonicTime> ready{}; // The first session with the server.
};

// Healthy means: the board is up, samples have flowed in both directions without a break, and
// nothing failed for the stable time. The server and Wi-Fi do not count, because a robot at home
// without a network is not broken. It is a statement about now, so a fault takes it back.
class Health {
  public:
    // About three rounds of a failed audio, which starts again after 5 s and blocks for up to 1.5
    // s. Short enough that one failed start still fits in the 30 s that MIGRATION gives a pending
    // image.
    static constexpr std::uint64_t stable_us = 20'000'000;

    // Regularly after the bring-up. True while the robot is healthy.
    bool poll(const Vitals &vitals, hal::MonotonicTime now) noexcept;

  private:
    std::optional<std::uint64_t> calm_since_us_{};
    std::uint32_t faults_{};
};

} // namespace mikrobi::startup

#endif
