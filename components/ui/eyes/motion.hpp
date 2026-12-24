#ifndef MIKROBI_UI_EYES_MOTION_HPP
#define MIKROBI_UI_EYES_MOTION_HPP

#include "mikrobi/hal/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

// The clockwork of both eye styles. Integer math, so every target draws the same picture. A share
// is 0 to 256.
namespace mikrobi::ui {

inline std::uint64_t elapsed_ms(hal::MonotonicTime since, hal::MonotonicTime now) noexcept {
    return now.us > since.us ? (now.us - since.us) / 1000 : 0;
}

// A well mixed 32-bit value for one time window of one seed.
inline std::uint32_t noise(std::uint32_t seed, std::uint64_t window) noexcept {
    auto value = static_cast<std::uint32_t>(window) * 0x9e3779b1U + seed;
    value = (value ^ (value >> 16U)) * 0x85ebca6bU;
    value = (value ^ (value >> 13U)) * 0xc2b2ae35U;
    return value ^ (value >> 16U);
}

// Smooth start and stop over `length`, 0 to 256.
inline int eased(std::uint64_t elapsed, std::uint64_t length) noexcept {
    const auto t = static_cast<int>(std::min(elapsed, length) * 256 / length);
    return t * t * (768 - 2 * t) / 65536;
}

// Rises and falls once per period, 0 to 256.
inline int wave(std::uint64_t elapsed, std::uint64_t period) noexcept {
    const auto phase = static_cast<int>(elapsed % period * 512 / period);
    return phase <= 256 ? phase : 512 - phase;
}

inline int mix(int from, int to, int share) noexcept { return from + (to - from) * share / 256; }

// 1024 steps make one turn, and the result is -1024 to 1024.
inline int sine(int turn) noexcept {
    constexpr std::array<int, 17> quarter{0,   100, 200, 297, 392, 483,  569,  650, 724,
                                          792, 851, 903, 946, 980, 1004, 1019, 1024};
    const auto phase = static_cast<unsigned>(turn) % 1024U;
    const auto rising = phase % 512U <= 256U ? phase % 512U : 512U - phase % 512U;
    const auto at = static_cast<std::size_t>(rising / 16U);
    const int rest = static_cast<int>(rising % 16U);
    const int value =
        rest == 0 ? quarter[at] : quarter[at] + (quarter[at + 1] - quarter[at]) * rest / 16;
    return phase < 512U ? value : -value;
}
inline int cosine(int turn) noexcept { return sine(turn + 256); }

} // namespace mikrobi::ui
#endif
