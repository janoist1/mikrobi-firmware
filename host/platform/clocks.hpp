#ifndef MIKROBI_HOST_PLATFORM_CLOCKS_HPP
#define MIKROBI_HOST_PLATFORM_CLOCKS_HPP

#include <atomic>
#include <cstdint>
#include <optional>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/wall_clock.hpp"

namespace mikrobi::host {

// Host time since construction. Keeps counting while the host sleeps.
class HostMonotonicClock final : public hal::MonotonicClock {
  public:
    HostMonotonicClock() noexcept;
    hal::MonotonicTime now() const noexcept override;

  private:
    std::uint64_t origin_us_;
};

// Virtual time. It moves only when the scenario advances it, never backwards, and
// stops at the end of its range.
class SteppedClock final : public hal::MonotonicClock {
  public:
    hal::MonotonicTime now() const noexcept override { return {us_.load()}; }
    void advance(std::uint64_t us) noexcept;

  private:
    std::atomic<std::uint64_t> us_{0};
};

// UTC injected by the composition, carried forward by a monotonic clock. It starts unknown.
// Setting it again models a jump in either direction. A time past the end of the range is unknown.
// Used from one owner context.
class InjectedWallClock final : public hal::WallClock {
  public:
    explicit InjectedWallClock(const hal::MonotonicClock &monotonic) noexcept
        : monotonic_(monotonic) {}
    hal::Status read(hal::WallTime &output) const noexcept override;
    void set(hal::WallTime utc) noexcept;
    void set_unknown() noexcept { anchor_.reset(); }

  private:
    struct Anchor {
        hal::WallTime utc;
        hal::MonotonicTime at;
    };
    const hal::MonotonicClock &monotonic_;
    std::optional<Anchor> anchor_;
};

// The host's own UTC. A composition that trusts it passes it to InjectedWallClock::set.
hal::WallTime host_utc() noexcept;

} // namespace mikrobi::host

#endif
