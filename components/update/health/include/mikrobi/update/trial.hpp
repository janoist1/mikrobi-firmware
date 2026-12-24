#ifndef MIKROBI_UPDATE_TRIAL_HPP
#define MIKROBI_UPDATE_TRIAL_HPP

#include <cstdint>
#include <optional>

#include "mikrobi/update/boot.hpp"

namespace mikrobi::update {

// The time in which a new image has to prove itself, from its start (`health_ms` of services-v1.0).
// The only number. What else needs a time derives it from this one.
inline constexpr std::uint64_t health_us = 30'000'000;

// What works right now. Server and network are missing on purpose: a robot without them is not
// broken.
struct Parts {
    bool settings{};        // Readable.
    bool screen{};          // It has shown a picture.
    bool sound{};           // Samples flow in both directions.
    bool button{};          // It can be read.
    bool wake{};            // The detector runs.
    bool wifi_driver{};     // Started, connected or not.
    bool tasks{};           // All of the main tasks have moved lately.
    bool memory{};          // Not below the limit since the last look.
    std::uint32_t faults{}; // Since the start. Any change is a fault.
};
// The first part that does not work, for the log. Null if all do.
const char *missing(const Parts &parts) noexcept;

enum class Health : std::uint8_t {
    waiting,
    proven,    // In order for long enough. Said once.
    overdue,   // The time is over. Said once.
    not_asked, // Nothing to prove, or not allowed to.
};

class Trial {
  public:
    static constexpr std::uint64_t calm_us = health_us / 3 * 2;

    // `began` is the start of the image.
    Trial(Role role, hal::MonotonicTime began) noexcept
        : began_(began), open_(role == Role::update_trial) {}

    // Regularly, every 100 ms or so.
    Health poll(const Parts &parts, hal::MonotonicTime now) noexcept;

  private:
    const hal::MonotonicTime began_;
    bool open_;
    std::optional<std::uint64_t> calm_since_us_{};
    std::uint32_t faults_{};
};

// After `proven`. The mark in the slot comes first, so a power cut in between keeps the image.
// False: the slot has no mark, and the next restart returns to the previous image.
bool confirm(Slots &slots, Ledger &ledger) noexcept;
// After `overdue`. The caller restarts in any case.
void give_up(Slots &slots, Ledger &ledger) noexcept;

} // namespace mikrobi::update

#endif
