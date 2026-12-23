#ifndef MIKROBI_TLS_TIME_KEEPER_HPP
#define MIKROBI_TLS_TIME_KEEPER_HPP

#include <cstdint>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/tls/trusted_clock.hpp"

namespace mikrobi::tls {

// Where time comes from, SNTP on the robot. It repeats a lost request by itself, and asks again
// long after an answer. Neither call waits for the network.
class TimeSource {
  public:
    virtual ~TimeSource() = default;
    // Asks now. This replaces a request that still waits. False if that is impossible.
    virtual bool ask() noexcept = 0;
    // True once for each answer, with the time of this moment.
    virtual bool answer(hal::WallTime &utc) noexcept = 0;
};

// Gets the time for a TrustedClock and tells the composition when a TLS connection makes sense.
class TimeKeeper {
  public:
    // The waits after a refused answer or a failed request double from the first to the last.
    static constexpr std::uint64_t first_wait_us = 15'000'000, last_wait_us = 960'000'000;
    // A larger step means that certificates were judged by a wrong time.
    static constexpr std::int64_t correction_us = 60'000'000;

    // Everything is borrowed.
    TimeKeeper(TimeSource &source, const hal::MonotonicClock &monotonic, TrustedClock &utc) noexcept
        : source_(source), monotonic_(monotonic), utc_(utc) {}
    TimeKeeper(const TimeKeeper &) = delete;
    TimeKeeper &operator=(const TimeKeeper &) = delete;

    // Takes link::Link::online().
    void poll(std::uint32_t online) noexcept;
    // A certificate was refused, which a wrong clock explains. Asks at the next poll, instead of
    // hours later when the source would. Call it once per refusal. A request that still waits for
    // its turn after a refused answer keeps its time.
    void doubt() noexcept;
    // Not zero while there is a connection and trusted time. The number changes with the
    // connection and with a correction of the clock.
    std::uint32_t ready() const noexcept { return ready_; }

  private:
    void take_answer() noexcept;
    void ask() noexcept;
    void ask_later() noexcept;

    TimeSource &source_;
    const hal::MonotonicClock &monotonic_;
    TrustedClock &utc_;
    std::uint64_t due_ = 0; // The next request of ours, UINT64_MAX while the source has it.
    std::uint64_t window_us_ = first_wait_us;
    std::uint32_t online_ = 0;
    std::uint32_t ready_ = 0;
    std::uint32_t last_ready_ = 0;
};

} // namespace mikrobi::tls

#endif
