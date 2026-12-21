#include "clocks.hpp"

#include <time.h>

#include <algorithm>
#include <limits>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::host {

namespace {

// Both clocks include suspended time. CLOCK_MONOTONIC on Linux does not, and on macOS it is
// derived from the adjustable wall clock.
#ifdef __APPLE__
constexpr clockid_t kMonotonicClock = CLOCK_MONOTONIC_RAW;
#else
constexpr clockid_t kMonotonicClock = CLOCK_BOOTTIME;
#endif

std::int64_t read_us(clockid_t clock) noexcept {
    timespec value{};
    const auto result = clock_gettime(clock, &value);
    MIKROBI_ENSURE(result == 0);
    static_cast<void>(result);
    return std::int64_t{value.tv_sec} * 1'000'000 + value.tv_nsec / 1'000;
}

} // namespace

HostMonotonicClock::HostMonotonicClock() noexcept
    : origin_us_(static_cast<std::uint64_t>(read_us(kMonotonicClock))) {}

hal::MonotonicTime HostMonotonicClock::now() const noexcept {
    return {static_cast<std::uint64_t>(read_us(kMonotonicClock)) - origin_us_};
}

void SteppedClock::advance(std::uint64_t us) noexcept {
    auto before = us_.load();
    while (!us_.compare_exchange_weak(
        before, before + std::min(us, std::numeric_limits<std::uint64_t>::max() - before))) {
    }
}

hal::Status InjectedWallClock::read(hal::WallTime &output) const noexcept {
    if (!anchor_) {
        return hal::Status::clock_unknown;
    }
    constexpr auto latest = std::numeric_limits<std::int64_t>::max();
    const auto elapsed = monotonic_.now().us - anchor_->at.us;
    if (elapsed > static_cast<std::uint64_t>(latest)) {
        return hal::Status::clock_unknown;
    }
    const auto carried = static_cast<std::int64_t>(elapsed);
    if (anchor_->utc.unix_us > latest - carried) {
        return hal::Status::clock_unknown;
    }
    output = {anchor_->utc.unix_us + carried};
    return hal::Status::ok;
}

void InjectedWallClock::set(hal::WallTime utc) noexcept { anchor_ = {utc, monotonic_.now()}; }

hal::WallTime host_utc() noexcept { return {read_us(CLOCK_REALTIME)}; }

} // namespace mikrobi::host
