#ifndef MIKROBI_UI_RASTER_HPP
#define MIKROBI_UI_RASTER_HPP

#include "mikrobi/contract/contract.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace mikrobi::ui {

struct Rect {
    int x;
    int y;
    int width;
    int height;
};

// Tightly packed native RGB565. The caller owns width * rows writable pixels.
// Coordinates are in the full image. Both primitives clip against the strip,
// treat empty rectangles as no-ops and clamp radius to half the shorter side.
struct Strip {
    std::uint16_t *pixels;
    std::uint16_t width;
    std::uint16_t y;
    std::uint16_t rows;

    void rectangle(Rect rect, std::uint16_t color) const noexcept { rounded(rect, 0, color); }

    void rounded(Rect rect, int radius, std::uint16_t color) const noexcept {
        MIKROBI_REQUIRE(pixels != nullptr);
        if (!pixels || rect.width <= 0 || rect.height <= 0) {
            return;
        }
        using Wide = std::int64_t;
        const Wide left = std::max(0, rect.x);
        const Wide right = std::min<Wide>(width, Wide{rect.x} + rect.width);
        const Wide top = std::max<int>(y, rect.y);
        const Wide bottom = std::min<Wide>(y + rows, Wide{rect.y} + rect.height);
        if (left >= right) {
            return;
        }
        const Wide r = std::clamp(radius, 0, std::min(rect.width, rect.height) / 2);
        for (auto row = top; row < bottom; ++row) {
            auto *line = pixels + static_cast<std::size_t>(row - y) * width;
            // Twice the pixel-center distance keeps even diameters symmetric.
            const auto dy = corner(row - rect.y, rect.height, r);
            if (dy == 0) {
                std::fill(line + left, line + right, color);
                continue;
            }
            for (auto x = left; x < right; ++x) {
                const auto dx = corner(x - rect.x, rect.width, r);
                if (dx * dx + dy * dy <= 4 * r * r) {
                    line[x] = color;
                }
            }
        }
    }

  private:
    static std::int64_t corner(std::int64_t offset, int extent, std::int64_t radius) noexcept {
        const auto edge = std::min(offset, extent - 1 - offset);
        return std::max<std::int64_t>(0, 2 * (radius - edge) - 1);
    }
};

} // namespace mikrobi::ui
#endif
