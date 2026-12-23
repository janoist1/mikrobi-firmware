#ifndef MIKROBI_UI_SCENE_HPP
#define MIKROBI_UI_SCENE_HPP

#include "mikrobi/ui/boot.hpp"
#include "mikrobi/ui/raster.hpp"
#include "mikrobi/ui/text.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace mikrobi::ui {

// Disjoint screen regions. Nothing is ever drawn outside its own region, so the transit line
// and the badge stay clear of every pose, caption and mark.
enum Region : std::size_t { left_eye, right_eye, mark, badge, caption, transit, region_count };

struct Layout {
    Rect screen{};
    int text_scale{1};
    std::array<Rect, region_count> regions{};
};

// Text needs at least 96 x 80 pixels. A strip slot must hold a full row.
constexpr bool supported(Geometry size) noexcept {
    return size.width >= 96 && size.height >= 80 && size.width <= StripSlot{}.size() &&
           size.height <= StripSlot{}.size();
}
// Requires a supported geometry. All sizes follow from it.
Layout layout_for(Geometry size) noexcept;

enum class Kind : std::uint8_t {
    none,
    rounded, // A rounded rectangle with this radius.
    dome,    // Rounded only at the top.
    lid,     // Filled from the top edge down to a line from `left` to `right` rows.
};

struct Shape {
    Kind kind{Kind::none};
    Rect box{};
    int radius{};
    int left{};
    int right{};
    std::uint16_t color{};
};

// Shapes are painted in order over black, then the lines.
struct Layer {
    std::array<Shape, 5> shapes{};
    std::array<Line, 2> lines{};
};

using Scene = std::array<Layer, region_count>;

bool empty(Rect rect) noexcept;
bool contains(Rect outer, Rect inner) noexcept;
Rect unite(Rect left, Rect right) noexcept;

// The bounds of everything that differs between two versions of a layer. Empty when equal.
Rect changed(const Layer &before, const Layer &after) noexcept;

// Paint the area into tightly packed pixels, `area.width` per row. Any split of the screen into
// areas gives the same image. Requires an area inside the screen.
void paint(const Scene &scene, Rect area, std::uint16_t *pixels) noexcept;

} // namespace mikrobi::ui
#endif
