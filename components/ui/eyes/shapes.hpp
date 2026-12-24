#ifndef MIKROBI_UI_EYES_SHAPES_HPP
#define MIKROBI_UI_EYES_SHAPES_HPP

#include "mikrobi/ui/scene.hpp"

#include <algorithm>

namespace mikrobi::ui {

inline Rect centered(Rect area, int width, int height) noexcept {
    return {area.x + (area.width - width) / 2, area.y + (area.height - height) / 2, width, height};
}

inline Shape pill(Rect box, std::uint16_t color) noexcept {
    return {Kind::rounded, box, std::min(box.width, box.height) / 2, 0, 0, color};
}

} // namespace mikrobi::ui
#endif
