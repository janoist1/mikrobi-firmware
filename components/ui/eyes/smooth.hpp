#ifndef MIKROBI_UI_EYES_SMOOTH_HPP
#define MIKROBI_UI_EYES_SMOOTH_HPP

#include "mikrobi/ui/scene.hpp"

namespace mikrobi::ui {

// `from` for 0 up to `to` for 32.
constexpr std::uint16_t blend(std::uint16_t from, std::uint16_t to, unsigned share) noexcept {
    // Green in the upper half and the rest in the lower one leave room for the products.
    const auto spread = [](std::uint32_t c) { return (c | c << 16U) & 0x07e0f81fU; };
    const auto sum = (spread(from) * (32 - share) + spread(to) * share) >> 5U & 0x07e0f81fU;
    return static_cast<std::uint16_t>(sum | sum >> 16U);
}

// One of the smooth kinds. The box is relative to the strip in x.
void paint_smooth(const Strip &strip, const Shape &shape) noexcept;

} // namespace mikrobi::ui
#endif
