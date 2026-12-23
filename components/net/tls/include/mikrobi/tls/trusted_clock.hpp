#ifndef MIKROBI_TLS_TRUSTED_CLOCK_HPP
#define MIKROBI_TLS_TRUSTED_CLOCK_HPP

#include <cstdint>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/wall_clock.hpp"

namespace mikrobi::tls {

// UTC for certificate checks. It is unknown until a time source delivers a believable time, and
// then runs on with the monotonic clock. Neither the build time nor the system clock stands in for
// a missing answer: they cannot show that a certificate has expired.
//
// Believable means within the given bounds. The lower one is the time of the build, so nobody can
// move the robot back to a time in which an old certificate was valid. Beyond the upper one the
// clock is unknown again. Used from one owner context.
class TrustedClock final : public hal::WallClock {
  public:
    // The monotonic clock is borrowed.
    TrustedClock(const hal::MonotonicClock &monotonic, hal::WallTime earliest,
                 hal::WallTime latest) noexcept
        : monotonic_(monotonic), earliest_us_(earliest.unix_us), latest_us_(latest.unix_us) {}

    // Takes the time of this moment. An unbelievable one is refused and changes nothing.
    bool set(hal::WallTime utc) noexcept;
    hal::Status read(hal::WallTime &output) const noexcept override {
        const auto utc_us = offset_us_ + static_cast<std::int64_t>(monotonic_.now().us);
        if (!known_ || !believable(utc_us)) {
            return hal::Status::clock_unknown;
        }
        output.unix_us = utc_us;
        return hal::Status::ok;
    }
    std::uint32_t refused() const noexcept { return refused_; }

  private:
    bool believable(std::int64_t utc_us) const noexcept {
        return utc_us >= earliest_us_ && utc_us <= latest_us_;
    }

    const hal::MonotonicClock &monotonic_;
    std::int64_t earliest_us_, latest_us_;
    std::int64_t offset_us_ = 0; // From monotonic time to UTC.
    bool known_ = false;
    std::uint32_t refused_ = 0;
};

} // namespace mikrobi::tls

#endif
