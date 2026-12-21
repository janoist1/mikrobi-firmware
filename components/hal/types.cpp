#include "mikrobi/hal/types.hpp"

#include <limits>

namespace mikrobi::hal {

namespace {
constexpr auto kMax = std::numeric_limits<std::uint64_t>::max();
constexpr std::uint64_t kMicrosPerSecond = 1'000'000;
} // namespace

bool advance(SamplePosition start, SampleDuration count, SamplePosition &end) noexcept {
    if (count.value > kMax - start.value) {
        return false;
    }
    end = {start.value + count.value};
    return true;
}

bool distance(SamplePosition start, SamplePosition end, SampleDuration &count) noexcept {
    if (end.value < start.value) {
        return false;
    }
    count = {end.value - start.value};
    return true;
}

bool counter_delta(std::uint32_t before, std::uint32_t after, SampleDuration &count) noexcept {
    const auto delta = static_cast<std::uint32_t>(after - before);
    if (delta >= (std::uint32_t{1} << 31)) {
        return false;
    }
    count = {delta};
    return true;
}

bool duration_us(SampleDuration count, SampleRate rate, std::uint64_t &microseconds) noexcept {
    if (rate.hz == 0) {
        return false;
    }
    const auto seconds = count.value / rate.hz;
    const auto fractional_us = (count.value % rate.hz) * kMicrosPerSecond / rate.hz;
    if (seconds > (kMax - fractional_us) / kMicrosPerSecond) {
        return false;
    }
    microseconds = seconds * kMicrosPerSecond + fractional_us;
    return true;
}

} // namespace mikrobi::hal
