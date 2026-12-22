#include "mikrobi/ui/text.hpp"

#include <algorithm>

namespace mikrobi::ui {
namespace {

// Drawn for this project. Each word is one row from the top of a capital down, optionally
// followed by descender rows. The first word sets the width.
struct Drawing {
    char32_t code{};
    std::string_view rows{};
};

constexpr std::array drawings{
    Drawing{U'\uFFFD', "##### #...# #...# #...# #...# #...# #####"},
    Drawing{U' ', "..."},
    Drawing{U'A', ".###. #...# #...# ##### #...# #...# #...#"},
    Drawing{U'B', "####. #...# #...# ####. #...# #...# ####."},
    Drawing{U'C', ".#### #.... #.... #.... #.... #.... .####"},
    Drawing{U'D', "####. #...# #...# #...# #...# #...# ####."},
    Drawing{U'E', "#### #... #... ###. #... #... ####"},
    Drawing{U'F', "#### #... #... ###. #... #... #..."},
    Drawing{U'G', ".#### #.... #.... #..## #...# #...# .####"},
    Drawing{U'H', "#...# #...# #...# ##### #...# #...# #...#"},
    Drawing{U'I', "### .#. .#. .#. .#. .#. ###"},
    Drawing{U'J', "..## ...# ...# ...# ...# #..# .##."},
    Drawing{U'K', "#...# #..#. #.#.. ##... #.#.. #..#. #...#"},
    Drawing{U'L', "#... #... #... #... #... #... ####"},
    Drawing{U'M', "#...# ##.## #.#.# #.#.# #...# #...# #...#"},
    Drawing{U'N', "#...# ##..# ##..# #.#.# #..## #..## #...#"},
    Drawing{U'O', ".###. #...# #...# #...# #...# #...# .###."},
    Drawing{U'P', "####. #...# #...# ####. #.... #.... #...."},
    Drawing{U'Q', ".###. #...# #...# #...# #.#.# #..#. .##.#"},
    Drawing{U'R', "####. #...# #...# ####. #.#.. #..#. #...#"},
    Drawing{U'S', ".#### #.... #.... .###. ....# ....# ####."},
    Drawing{U'T', "##### ..#.. ..#.. ..#.. ..#.. ..#.. ..#.."},
    Drawing{U'U', "#...# #...# #...# #...# #...# #...# .###."},
    Drawing{U'V', "#...# #...# #...# #...# .#.#. .#.#. ..#.."},
    Drawing{U'W', "#...# #...# #...# #.#.# #.#.# ##.## #...#"},
    Drawing{U'X', "#...# #...# .#.#. ..#.. .#.#. #...# #...#"},
    Drawing{U'Y', "#...# #...# .#.#. ..#.. ..#.. ..#.. ..#.."},
    Drawing{U'Z', "##### ....# ...#. ..#.. .#... #.... #####"},
    Drawing{U'a', "..... ..... .###. ....# .#### #...# .####"},
    Drawing{U'b', "#.... #.... ####. #...# #...# #...# ####."},
    Drawing{U'c', ".... .... .### #... #... #... .###"},
    Drawing{U'd', "....# ....# .#### #...# #...# #...# .####"},
    Drawing{U'e', "..... ..... .###. #...# ##### #.... .####"},
    Drawing{U'f', "..## .#.. ###. .#.. .#.. .#.. .#.."},
    Drawing{U'g', "..... ..... .#### #...# #...# #...# .#### ....# .###."},
    Drawing{U'h', "#.... #.... ####. #...# #...# #...# #...#"},
    Drawing{U'i', "# . # # # # #"},
    Drawing{U'j', "..# ... ..# ..# ..# ..# ..# ..# ##."},
    Drawing{U'k', "#... #... #..# #.#. ##.. #.#. #..#"},
    Drawing{U'l', "#. #. #. #. #. #. .#"},
    Drawing{U'm', "..... ..... ####. #.#.# #.#.# #.#.# #.#.#"},
    Drawing{U'n', "..... ..... ####. #...# #...# #...# #...#"},
    Drawing{U'o', "..... ..... .###. #...# #...# #...# .###."},
    Drawing{U'p', "..... ..... ####. #...# #...# #...# ####. #.... #...."},
    Drawing{U'q', "..... ..... .#### #...# #...# #...# .#### ....# ....#"},
    Drawing{U'r', ".... .... #.## ##.. #... #... #..."},
    Drawing{U's', ".... .... .### #... .##. ...# ###."},
    Drawing{U't', ".#.. .#.. ###. .#.. .#.. .#.. ..##"},
    Drawing{U'u', "..... ..... #...# #...# #...# #...# .####"},
    Drawing{U'v', "..... ..... #...# #...# #...# .#.#. ..#.."},
    Drawing{U'w', "..... ..... #.#.# #.#.# #.#.# #.#.# .#.#."},
    Drawing{U'x', "..... ..... #...# .#.#. ..#.. .#.#. #...#"},
    Drawing{U'y', "..... ..... #...# #...# #...# #...# .#### ....# .###."},
    Drawing{U'z', ".... .... #### ...# .##. #... ####"},
    Drawing{U'\u0131', "# # # # #"}, // Dotless i. Raised to the x-height below.
    Drawing{U'0', ".###. #...# #..## #.#.# ##..# #...# .###."},
    Drawing{U'1', ".#. ##. .#. .#. .#. .#. ###"},
    Drawing{U'2', ".###. #...# ....# ..##. .#... #.... #####"},
    Drawing{U'3', "####. ....# ....# .###. ....# ....# ####."},
    Drawing{U'4', "...#. ..##. .#.#. #..#. ##### ...#. ...#."},
    Drawing{U'5', "##### #.... ####. ....# ....# #...# .###."},
    Drawing{U'6', ".###. #.... #.... ####. #...# #...# .###."},
    Drawing{U'7', "##### ....# ...#. ...#. ..#.. ..#.. ..#.."},
    Drawing{U'8', ".###. #...# #...# .###. #...# #...# .###."},
    Drawing{U'9', ".###. #...# #...# .#### ....# ....# .###."},
    Drawing{U'.', ". . . . . . #"},
    Drawing{U',', ".. .. .. .. .. .. .# #."},
    Drawing{U':', ". . # . . . #"},
    Drawing{U';', ".. .. .# .. .. .. .# #."},
    Drawing{U'!', "# # # # # . #"},
    Drawing{U'?', ".###. #...# ....# ..##. ..#.. ..... ..#.."},
    Drawing{U'-', "... ... ... ... ###"},
    Drawing{U'\u2013', "..... ..... ..... ..... #####"},
    Drawing{U'\u2026', "..... ..... ..... ..... ..... ..... #.#.#"},
    Drawing{U'\'', "# #"},
    Drawing{U'"', "#.# #.#"},
    Drawing{U'\u201D', ".#.# #.#."},
    Drawing{U'\u201E', ".... .... .... .... .... .... .#.# #.#."},
    Drawing{U'(', ".# #. #. #. #. #. .#"},
    Drawing{U')', "#. .# .# .# .# .# #."},
    Drawing{U'/', "..# ..# .#. .#. .#. #.. #.."},
    Drawing{U'%', "##..# ##.#. ...#. ..#.. .#... .#.## #..##"},
    Drawing{U'+', "..... ..... ..#.. ..#.. ##### ..#.. ..#.."},
    Drawing{U'=', ".... .... .... #### .... ####"},
    Drawing{U'&', ".##.. #..#. #.#.. .#... #.#.# #..#. .##.#"},
    Drawing{U'\u00B0', ".#. #.# .#."},
    Drawing{U'\u20AC', "..### .#... ####. .#... ####. .#... ..###"},
};

// Letters with a mark, built from a base letter.
struct Accented {
    char32_t code{};
    char32_t base{};
    char mark{}; // ' acute, : diaeresis, " double acute.
};

constexpr std::array accents{
    Accented{U'\u00C1', U'A', '\''}, Accented{U'\u00C9', U'E', '\''},
    Accented{U'\u00CD', U'I', '\''}, Accented{U'\u00D3', U'O', '\''},
    Accented{U'\u00D6', U'O', ':'},  Accented{U'\u0150', U'O', '"'},
    Accented{U'\u00DA', U'U', '\''}, Accented{U'\u00DC', U'U', ':'},
    Accented{U'\u0170', U'U', '"'},  Accented{U'\u00E1', U'a', '\''},
    Accented{U'\u00E9', U'e', '\''}, Accented{U'\u00ED', U'\u0131', '\''},
    Accented{U'\u00F3', U'o', '\''}, Accented{U'\u00F6', U'o', ':'},
    Accented{U'\u0151', U'o', '"'},  Accented{U'\u00FA', U'u', '\''},
    Accented{U'\u00FC', U'u', ':'},  Accented{U'\u0171', U'u', '"'},
};

struct Glyph {
    char32_t code{};
    int width{};
    // Bit 0 is the leftmost cell.
    std::array<std::uint8_t, glyph_height> rows{};
};

constexpr int capital_top = 3;
constexpr int small_top = 5;

constexpr void stamp(Glyph &glyph, std::string_view art, int x, int top) noexcept {
    int row = top;
    int column = x;
    for (const char cell : art) {
        if (cell == ' ') {
            ++row;
            column = x;
            continue;
        }
        auto &bits = glyph.rows[static_cast<std::size_t>(row)];
        bits = static_cast<std::uint8_t>(bits | (cell == '#' ? 1U << column : 0U));
        ++column;
    }
}

constexpr int art_width(std::string_view art) noexcept {
    return static_cast<int>(std::min(art.find(' '), art.size()));
}

constexpr auto make_alphabet() noexcept {
    std::array<Glyph, drawings.size() + accents.size()> glyphs{};
    std::size_t count = 0;
    for (const auto &drawing : drawings) {
        auto &glyph = glyphs[count++];
        glyph.code = drawing.code;
        glyph.width = art_width(drawing.rows);
        stamp(glyph, drawing.rows, 0, drawing.code == U'\u0131' ? small_top : capital_top);
    }
    for (const auto &accent : accents) {
        auto &glyph = glyphs[count++];
        for (const auto &base : glyphs) {
            if (base.code == accent.base) {
                glyph = base;
            }
        }
        glyph.code = accent.code;
        const bool capital = accent.base < U'a';
        const std::string_view art = accent.mark == '\''  ? ".# #."
                                     : accent.mark == ':' ? "... #.#"
                                                          : ".#.# #.#.";
        const int width = art_width(art);
        glyph.width = std::max(glyph.width, width);
        // Lean right of the center, as an acute rises to the right.
        stamp(glyph, art, (glyph.width - width + 1) / 2, capital ? 0 : small_top - 3);
    }
    return glyphs;
}

constexpr auto alphabet = make_alphabet();
constexpr std::uint8_t box = 0;
constexpr std::uint8_t space = 1;
static_assert(alphabet.size() < 256);
static_assert(alphabet[box].code == U'\uFFFD' && alphabet[space].code == U' ');

constexpr std::uint8_t find_glyph(char32_t code) noexcept {
    for (std::size_t i = 0; i < alphabet.size(); ++i) {
        if (alphabet[i].code == code) {
            return static_cast<std::uint8_t>(i);
        }
    }
    return box;
}

constexpr std::uint8_t ellipsis = find_glyph(U'\u2026');
static_assert(ellipsis != box);

// Typographic variants share a drawing.
char32_t folded(char32_t code) noexcept {
    switch (code) {
    case U'\u2014':
    case U'\u2212':
        return U'\u2013';
    case U'\u2018':
    case U'\u2019':
        return U'\'';
    case U'\u201C':
        return U'\u201D';
    case U'\u2010':
    case U'\u2011':
        return U'-';
    default:
        return code <= U' ' || code == U'\u007F' || code == U'\u00A0' ? U' ' : code;
    }
}

// Decode one strictly valid sequence, or return U+FFFD and consume a single byte.
char32_t next_code(std::string_view &text) noexcept {
    const auto byte = [&text](std::size_t i) { return static_cast<std::uint8_t>(text[i]); };
    const auto lead = byte(0);
    const std::size_t length = lead < 0x80   ? 1
                               : lead < 0xC2 ? 0
                               : lead < 0xE0 ? 2
                               : lead < 0xF0 ? 3
                               : lead < 0xF5 ? 4
                                             : 0;
    char32_t code = length < 2 ? lead : lead & (0x7FU >> length);
    bool valid = length > 0 && length <= text.size();
    for (std::size_t i = 1; valid && i < length; ++i) {
        valid = (byte(i) & 0xC0U) == 0x80;
        code = code << 6U | (byte(i) & 0x3FU);
    }
    valid = valid && !(length == 3 && (code < 0x800 || (code >= 0xD800 && code < 0xE000))) &&
            !(length == 4 && (code < 0x10000 || code > 0x10FFFF));
    text.remove_prefix(valid ? length : 1);
    return valid ? code : U'\uFFFD';
}

int advance_of(std::uint8_t glyph) noexcept { return alphabet[glyph].width + 1; }

void append(Line &line, std::uint8_t glyph) noexcept {
    line.width += advance_of(glyph) - (line.size == 0 ? 1 : 0);
    line.glyphs[line.size++] = glyph;
}

} // namespace

bool operator==(const Text &left, const Text &right) noexcept {
    return left.size == right.size &&
           std::equal(left.glyphs.begin(), left.glyphs.begin() + left.size, right.glyphs.begin());
}

bool operator==(const Line &left, const Line &right) noexcept {
    return left.size == right.size && left.x == right.x && left.y == right.y &&
           left.scale == right.scale && left.color == right.color &&
           std::equal(left.glyphs.begin(), left.glyphs.begin() + left.size, right.glyphs.begin());
}

Text decode_text(std::string_view utf8) noexcept {
    Text text{};
    bool gap = false; // A run of spaces counts once, and only between characters.
    while (!utf8.empty()) {
        const auto glyph = find_glyph(folded(next_code(utf8)));
        if (glyph == space) {
            gap = text.size > 0;
            continue;
        }
        if (text.size + (gap ? 1U : 0U) >= text.glyphs.size()) {
            text.size = text.glyphs.size();
            text.glyphs.back() = ellipsis;
            break;
        }
        if (gap) {
            text.glyphs[text.size++] = space;
            gap = false;
        }
        text.glyphs[text.size++] = glyph;
    }
    return text;
}

Line take_line(const Text &text, std::size_t &begin, int cells) noexcept {
    MIKROBI_REQUIRE(begin <= text.size && cells >= 5);
    if (begin < text.size && text.glyphs[begin] == space) {
        ++begin; // Left over after an overlong word.
    }
    Line line{};
    Line whole_words{};
    auto next = begin;
    auto after_words = begin;
    while (next < text.size && line.size < line.glyphs.size()) {
        const auto glyph = text.glyphs[next];
        if (glyph == space) {
            whole_words = line;
            after_words = next + 1;
        } else if (line.width + advance_of(glyph) - (line.size == 0 ? 1 : 0) > cells) {
            break;
        }
        append(line, glyph);
        ++next;
    }
    const bool cut = next < text.size && whole_words.size > 0;
    begin = cut ? after_words : next;
    return cut ? whole_words : line;
}

Line fit_line(const Text &text, int cells) noexcept {
    MIKROBI_REQUIRE(cells >= 5);
    Line line{};
    Line shortened{}; // The longest prefix that leaves room for the ellipsis.
    for (std::size_t i = 0; i < text.size; ++i) {
        auto cut = line;
        append(cut, ellipsis);
        if (cut.width <= cells) {
            shortened = cut;
        }
        if (line.size + 1U == line.glyphs.size()) {
            return shortened;
        }
        append(line, text.glyphs[i]);
        if (line.width > cells) {
            return shortened;
        }
    }
    return line;
}

void place_line(Line &line, Rect area, int scale, std::uint16_t color) noexcept {
    MIKROBI_REQUIRE(scale > 0 && line.width * scale <= area.width);
    line.width *= scale;
    line.scale = scale;
    line.color = color;
    line.x = area.x + (area.width - line.width) / 2;
    line.y = area.y + (area.height - glyph_height * scale) / 2;
}

void paint_line(const Strip &strip, const Line &line, int origin_x) noexcept {
    int x = line.x - origin_x;
    for (std::size_t i = 0; i < line.size; ++i) {
        const auto &glyph = alphabet[line.glyphs[i]];
        for (int row = 0; row < glyph_height; ++row) {
            const unsigned bits = glyph.rows[static_cast<std::size_t>(row)];
            for (int column = 0; column < glyph.width; ++column) {
                if ((bits >> static_cast<unsigned>(column) & 1U) != 0) {
                    strip.rectangle({x + column * line.scale, line.y + row * line.scale, line.scale,
                                     line.scale},
                                    line.color);
                }
            }
        }
        x += (glyph.width + 1) * line.scale;
    }
}

} // namespace mikrobi::ui
