#include <doctest.h>

#include "mikrobi/ui/text.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace {
using namespace mikrobi::ui;

constexpr std::uint16_t ink = 7;

std::vector<std::string> drawn(std::string_view utf8, int cells) {
    const auto text = decode_text(utf8);
    std::size_t begin = 0;
    auto line = take_line(text, begin, cells);
    std::vector<std::uint16_t> pixels(static_cast<std::size_t>(cells * glyph_height));
    place_line(line, {0, 0, line.width, glyph_height}, 1, ink);
    paint_line({pixels.data(), static_cast<std::uint16_t>(cells), 0, glyph_height}, line, 0);
    std::vector<std::string> rows;
    for (std::size_t y = 0; y < glyph_height; ++y) {
        std::string row;
        for (int x = 0; x < line.width; ++x) {
            row += pixels[y * static_cast<std::size_t>(cells) + static_cast<std::size_t>(x)] == ink
                       ? '#'
                       : '.';
        }
        rows.push_back(row);
    }
    return rows;
}

std::uint8_t only(std::string_view utf8) {
    const auto text = decode_text(utf8);
    REQUIRE(text.size == 1);
    return text.glyphs[0];
}

} // namespace

TEST_CASE("every Hungarian letter and caption sign has its own drawing") {
    const std::string_view letters =
        "AÁBCDEÉFGHIÍJKLMNOÓÖŐPQRSTUÚÜŰVWXYZaábcdeéfghiíjklmnoóöőpqrstuúüűvwxyz"
        "0123456789.,:;!?-–…'\"”„()/%+=&°€";
    const auto text = decode_text(letters);
    REQUIRE(text.size == 70 + 10 + 22);
    const auto box = only("\xff");
    std::vector<std::vector<std::string>> seen{drawn("\xff", 5)};
    std::size_t start = 0;
    for (std::size_t i = 0; i < text.size; ++i) {
        std::size_t end = start + 1;
        while (end < letters.size() && (static_cast<unsigned char>(letters[end]) & 0xc0U) == 0x80) {
            ++end;
        }
        const auto letter = letters.substr(start, end - start);
        CAPTURE(std::string(letter));
        CHECK(text.glyphs[i] != box);
        const auto picture = drawn(letter, 5);
        for (const auto &other : seen) {
            CHECK(picture != other);
        }
        seen.push_back(picture);
        start = end;
    }
}

TEST_CASE("accents sit one clear row above the letter body") {
    const std::vector<std::string> expected{
        "..#.#.........", //
        ".#.#..........", //
        "........#.#..#", //
        ".###...#.#..#.", //
        "#...#.........", //
        "#...#.#...#.#.", //
        "#...#.#...#.#.", //
        "#...#.#...#.#.", //
        "#...#.#...#.#.", //
        ".###...####.#.", //
        "..............", //
        "..............", //
    };
    CHECK(drawn("Őűí", 20) == expected);
}

TEST_CASE("malformed and foreign text becomes bounded boxes") {
    const auto box = only("\xff");
    struct Case {
        std::string_view bytes{};
        std::size_t boxes{};
    };
    const std::array cases{
        Case{"\x80", 1},
        Case{"\xc3", 1},
        Case{"\xc0\xaf", 2},
        Case{"\xe0\x80\x80", 3},
        Case{"\xed\xa0\x80", 3},
        Case{"\xf4\x90\x80\x80", 4},
        Case{"\xf0\x9f\x98\x80", 1},
        Case{"\xe4\xb8\xad", 1},
        Case{"\xf8\x88\x80\x80", 4},
        Case{"\xe2\x82", 2},
        Case{"\xf0\x80\x80\x80", 4},
        Case{"\xf0\x9f\x98", 3},
    };
    for (const auto &entry : cases) {
        const auto text = decode_text(std::string("a") + std::string(entry.bytes) + "b");
        REQUIRE(text.size == entry.boxes + 2);
        CHECK(text.glyphs[0] == only("a"));
        CHECK(text.glyphs[text.size - 1] == only("b"));
        for (std::size_t i = 1; i + 1 < text.size; ++i) {
            CHECK(text.glyphs[i] == box);
        }
    }
}

TEST_CASE("a combining mark is a box because input must be composed") {
    const auto text = decode_text("e\xcc\x81");
    REQUIRE(text.size == 2);
    CHECK(text.glyphs[0] == only("e"));
    CHECK(text.glyphs[1] == only("\xff"));
}

TEST_CASE("space runs fold and long input ends in an ellipsis") {
    CHECK(decode_text(" \t a\r\n\u00a0 b \n") == decode_text("a b"));
    CHECK(decode_text(" \n ").size == 0);
    CHECK(decode_text("—‘’“").glyphs[3] == only("”"));
    const auto exact = decode_text(std::string(text_capacity, 'x'));
    CHECK(exact.size == text_capacity);
    CHECK(exact.glyphs.back() == only("x"));
    CHECK(decode_text(std::string(text_capacity, 'x') + "  ") == exact);
    const auto cut = decode_text(std::string(text_capacity + 1, 'x'));
    CHECK(cut.size == text_capacity);
    CHECK(cut.glyphs.back() == only("…"));
    // The gap and the next letter no longer fit together.
    const auto gap = decode_text(std::string(text_capacity - 1, 'x') + " y");
    CHECK(gap.size == text_capacity);
    CHECK(gap.glyphs.back() == only("…"));
}

TEST_CASE("lines break at words and lose nothing but the spaces") {
    const std::string source =
        "Az árvíztűrő tükörfúrógép i i i megszentségteleníthetetlenségeskedés"
        "eitekért és kész, 1234567890!";
    const auto text = decode_text(source);
    const auto space = decode_text("a b").glyphs[1];
    std::vector<std::uint8_t> letters(text.glyphs.begin(), text.glyphs.begin() + text.size);
    letters.erase(std::remove(letters.begin(), letters.end(), space), letters.end());
    for (int cells = 5; cells <= 400; ++cells) {
        CAPTURE(cells);
        std::vector<std::uint8_t> collected;
        std::size_t begin = 0;
        while (begin < text.size) {
            const auto before = begin;
            const auto line = take_line(text, begin, cells);
            REQUIRE(begin > before);
            CHECK(line.width <= cells);
            CHECK(line.size > 0);
            CHECK(line.glyphs[0] != space);
            CHECK(line.glyphs[line.size - 1U] != space);
            collected.insert(collected.end(), line.glyphs.begin(), line.glyphs.begin() + line.size);
        }
        collected.erase(std::remove(collected.begin(), collected.end(), space), collected.end());
        CHECK(collected == letters);
    }
}

TEST_CASE("a word moves down whole when it fits on the next line") {
    const auto text = decode_text("jó reggelt");
    const int cells = fit_line(text, 400).width - 1;
    std::size_t begin = 0;
    CHECK(take_line(text, begin, cells) == fit_line(decode_text("jó"), 400));
    CHECK(begin == 3);
    CHECK(take_line(text, begin, cells) == fit_line(decode_text("reggelt"), 400));
    CHECK(begin == text.size);
}

TEST_CASE("one line keeps text that fits and cuts the rest with an ellipsis") {
    const auto text = decode_text("4-es villamos 3 perc");
    const auto whole = fit_line(text, 400);
    CHECK(whole.size == text.size);
    CHECK(fit_line(text, whole.width) == whole);
    for (int cells = 5; cells < whole.width; ++cells) {
        const auto cut = fit_line(text, cells);
        CHECK(cut.width <= cells);
        REQUIRE(cut.size > 0);
        CHECK(cut.glyphs[cut.size - 1U] == only("…"));
        CHECK(
            std::equal(cut.glyphs.begin(), cut.glyphs.begin() + cut.size - 1, text.glyphs.begin()));
    }
    const auto narrow = fit_line(decode_text(std::string(200, 'i')), 2000);
    CHECK(narrow.size < 200);
    CHECK(narrow.glyphs[narrow.size - 1U] == only("…"));
    CHECK(fit_line(decode_text(""), 5).size == 0);
}
