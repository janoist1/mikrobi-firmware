#include "mikrobi/ui/scene.hpp"

#include "smooth.hpp"

#include <algorithm>

namespace mikrobi::ui {
namespace {

bool same(Rect left, Rect right) noexcept {
    return left.x == right.x && left.y == right.y && left.width == right.width &&
           left.height == right.height;
}

bool same(const Fine &left, const Fine &right) noexcept {
    return left.x == right.x && left.y == right.y && left.width == right.width &&
           left.height == right.height && left.radius == right.radius && left.turn == right.turn &&
           left.upper == right.upper && left.tilt == right.tilt && left.lower == right.lower;
}

bool same(const Shape &left, const Shape &right) noexcept {
    return left.kind == right.kind && same(left.box, right.box) && left.radius == right.radius &&
           left.left == right.left && left.right == right.right && left.color == right.color &&
           same(left.fine, right.fine);
}

void paint_lid(const Strip &strip, const Shape &shape) noexcept {
    const auto &box = shape.box;
    const int first = std::max<int>(strip.y, box.y);
    const int last = std::min<int>(strip.y + strip.rows, box.y + box.height);
    const int span = std::max(1, box.width - 1);
    for (int y = first; y < last; ++y) {
        auto *line = strip.pixels + static_cast<std::size_t>(y - strip.y) * strip.width;
        for (int x = std::max(0, box.x); x < std::min<int>(strip.width, box.x + box.width); ++x) {
            const int column = x - box.x;
            if ((y - box.y) * span < shape.left * (span - column) + shape.right * column) {
                line[x] = shape.color;
            }
        }
    }
}

// A dome is the upper half of a rounded rectangle twice as high.
void paint_dome(const Strip &strip, const Shape &shape) noexcept {
    auto box = shape.box;
    const int first = std::max<int>(strip.y, box.y);
    const int last = std::min<int>(strip.y + strip.rows, box.y + box.height);
    if (first >= last) {
        return;
    }
    const Strip rows{strip.pixels + static_cast<std::size_t>(first - strip.y) * strip.width,
                     strip.width, static_cast<std::uint16_t>(first),
                     static_cast<std::uint16_t>(last - first)};
    box.height *= 2;
    rows.rounded(box, shape.radius, shape.color);
}

bool touches(Rect a, Rect b) noexcept {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height &&
           b.y < a.y + a.height;
}

void paint_shape(const Strip &strip, Shape shape, int origin_x) noexcept {
    shape.box.x -= origin_x;
    switch (shape.kind) {
    case Kind::none:
        break;
    case Kind::rounded:
        strip.rounded(shape.box, shape.radius, shape.color);
        break;
    case Kind::dome:
        paint_dome(strip, shape);
        break;
    case Kind::lid:
        paint_lid(strip, shape);
        break;
    default:
        paint_smooth(strip, shape);
        break;
    }
}

} // namespace

// Bottom up: transit line, two caption lines, then the face. The badge sits in the top right
// corner, and an equal margin on the left keeps the face centered. Below it both margins are free.
Layout layout_for(Geometry size) noexcept {
    MIKROBI_REQUIRE(supported(size));
    const int width = size.width;
    const int height = size.height;
    const int scale = std::max(1, std::min(width / 140, height / 112));
    const int line = glyph_height * scale;
    const Rect info{scale, height - scale - line, width - 2 * scale, line};
    const Rect words{scale, info.y - scale - 2 * line, width - 2 * scale, 2 * line};
    const Rect jobs{width - 16 * scale, scale, 15 * scale, line};
    const int side = 17 * scale;
    const int eye_width = (width - 2 * side) / 2;
    const int face_height = words.y - 2 * scale;
    const int mark_height = face_height / 5;
    const int eye_height = face_height - mark_height;

    Layout layout{{0, 0, width, height}, scale, {}};
    layout.regions[left_eye] = {side, scale, eye_width, eye_height};
    layout.regions[right_eye] = {width - side - eye_width, scale, eye_width, eye_height};
    layout.regions[mark] = {side, scale + eye_height, width - 2 * side, mark_height};
    layout.regions[badge] = jobs;
    layout.regions[caption] = words;
    layout.regions[transit] = info;
    const int top = jobs.y + jobs.height + scale;
    const Rect margin{scale, top, side - scale, words.y - scale - top};
    layout.regions[left_side] = margin;
    layout.regions[right_side] = {width - side, top, margin.width, margin.height};
    return layout;
}

bool empty(Rect rect) noexcept { return rect.width <= 0 || rect.height <= 0; }

bool contains(Rect outer, Rect inner) noexcept {
    return empty(inner) || (inner.x >= outer.x && inner.y >= outer.y &&
                            inner.x + inner.width <= outer.x + outer.width &&
                            inner.y + inner.height <= outer.y + outer.height);
}

Rect unite(Rect left, Rect right) noexcept {
    if (empty(left)) {
        return right;
    }
    if (empty(right)) {
        return left;
    }
    const int x = std::min(left.x, right.x);
    const int y = std::min(left.y, right.y);
    return {x, y, std::max(left.x + left.width, right.x + right.width) - x,
            std::max(left.y + left.height, right.y + right.height) - y};
}

Rect changed(const Layer &before, const Layer &after) noexcept {
    Rect bounds{};
    for (std::size_t i = 0; i < before.shapes.size(); ++i) {
        if (!same(before.shapes[i], after.shapes[i])) {
            bounds = unite(bounds, unite(before.shapes[i].box, after.shapes[i].box));
        }
    }
    for (std::size_t i = 0; i < before.lines.size(); ++i) {
        if (!(before.lines[i] == after.lines[i])) {
            bounds = unite(bounds, unite(before.lines[i].box(), after.lines[i].box()));
        }
    }
    return bounds;
}

void paint(const Scene &scene, Rect area, std::uint16_t *pixels) noexcept {
    MIKROBI_REQUIRE(pixels != nullptr && !empty(area) && area.x >= 0 && area.y >= 0);
    const Strip strip{pixels, static_cast<std::uint16_t>(area.width),
                      static_cast<std::uint16_t>(area.y), static_cast<std::uint16_t>(area.height)};
    strip.rectangle({0, area.y, area.width, area.height}, 0);
    for (const auto &layer : scene) {
        for (const auto &shape : layer.shapes) {
            if (touches(shape.box, area)) {
                paint_shape(strip, shape, area.x);
            }
        }
        for (const auto &line : layer.lines) {
            if (touches(line.box(), area)) {
                paint_line(strip, line, area.x);
            }
        }
    }
}

} // namespace mikrobi::ui
