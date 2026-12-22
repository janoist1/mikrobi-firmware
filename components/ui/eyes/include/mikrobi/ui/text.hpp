#ifndef MIKROBI_UI_TEXT_HPP
#define MIKROBI_UI_TEXT_HPP

#include "mikrobi/ui/raster.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

// Original proportional bitmap alphabet for Hungarian captions. One glyph is up to 5 cells
// wide and 12 high: 3 for capital accents, 7 for the body and 2 for descenders.
namespace mikrobi::ui {

inline constexpr int glyph_height = 12;
inline constexpr std::size_t text_capacity = 512;
inline constexpr std::size_t line_capacity = 64;

// Decoded text, one alphabet index per character. Input over 512 characters ends in an ellipsis,
// although the wire allows 2,048 bytes: a caption is one sentence, not a story.
struct Text {
    std::array<std::uint8_t, text_capacity> glyphs{};
    std::size_t size{};
};
bool operator==(const Text &left, const Text &right) noexcept;

// Whitespace and control characters become a space. A character outside the alphabet and each
// malformed UTF-8 byte become one box, so foreign or damaged text stays visible and bounded.
// Accented letters must arrive composed (NFC). A separate combining mark becomes a box.
Text decode_text(std::string_view utf8) noexcept;

// One positioned line. The box is width by glyph_height * scale pixels at x, y.
struct Line {
    std::array<std::uint8_t, line_capacity> glyphs{};
    std::uint8_t size{};
    int x{};
    int y{};
    int width{};
    int scale{1};
    std::uint16_t color{};

    Rect box() const noexcept { return {x, y, width, size ? glyph_height * scale : 0}; }
};
bool operator==(const Line &left, const Line &right) noexcept;

// Take the words that fit from `begin`, or part of one overlong word. `begin` advances past the
// break and any spaces there. Progress is guaranteed while text remains and cells >= 5.
Line take_line(const Text &text, std::size_t &begin, int cells) noexcept;
// The whole text on one line, cut with an ellipsis when it does not fit.
Line fit_line(const Text &text, int cells) noexcept;
// Center inside the area. The line must have been taken for at most area.width / scale cells.
void place_line(Line &line, Rect area, int scale, std::uint16_t color) noexcept;

// Coordinates are relative to the strip. Clips against it.
void paint_line(const Strip &strip, const Line &line, int origin_x) noexcept;

} // namespace mikrobi::ui
#endif
