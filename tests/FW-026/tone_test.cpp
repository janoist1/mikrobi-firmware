#include <doctest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string_view>
#include <vector>

#include "mikrobi/cues/explicit.hpp"
#include "mikrobi/ui/scene.hpp"

using namespace mikrobi;
using cues::Cue;
using cues::Notice;

namespace {
std::vector<std::int16_t> samples(Cue cue) {
    cues::Tone tone(cue);
    std::vector<std::int16_t> out;
    std::array<std::int16_t, 240> block{};
    while (const auto count = tone.read(block.data(), 240)) {
        out.insert(out.end(), block.begin(), block.begin() + count);
        REQUIRE(out.size() < 24'000);
    }
    CHECK(tone.read(block.data(), 240) == 0);
    return out;
}
} // namespace

TEST_CASE("a cue is short and soft, and it neither starts nor ends with a click") {
    std::vector<std::vector<std::int16_t>> all;
    for (const auto cue : {Cue::heard, Cue::unclear, Cue::sorry}) {
        CAPTURE(static_cast<int>(cue));
        const auto pcm = samples(cue);
        CHECK(pcm.size() >= 24 * 80);
        CHECK(pcm.size() <= 24 * 300);
        int top = 0, step = 0, before = 0;
        for (const int sample : pcm) {
            top = std::max(top, std::abs(sample));
            step = std::max(step, std::abs(sample - before));
            before = sample;
        }
        CHECK(top > cues::Tone::peak / 2);
        CHECK(top <= cues::Tone::peak);
        CHECK(step < cues::Tone::peak / 4); // The steepest slope of a sine of 700 Hz is 0.18.
        CHECK(pcm.front() == 0);
        CHECK(std::abs(before) < 10);
        CHECK(std::count(all.begin(), all.end(), pcm) == 0);
        all.push_back(pcm);
    }
}

TEST_CASE("every notice has its own words, which fit on the screen without a second page") {
    const auto area = ui::layout_for({296, 240}).regions[ui::caption];
    const int cells = area.width / ui::layout_for({296, 240}).text_scale;
    std::vector<std::string_view> seen;
    for (int i = 1; i <= static_cast<int>(Notice::unclear); ++i) {
        CAPTURE(i);
        const auto words = cues::caption(static_cast<Notice>(i));
        CHECK_FALSE(words.empty());
        CHECK(std::count(seen.begin(), seen.end(), words) == 0);
        seen.push_back(words);
        const auto text = ui::decode_text(words);
        CHECK(std::count(text.glyphs.begin(), text.glyphs.begin() + text.size, 0) == 0); // No box.
        std::size_t begin = 0;
        ui::take_line(text, begin, cells);
        ui::take_line(text, begin, cells);
        CHECK(begin == text.size);
    }
    CHECK(cues::caption(Notice::none).empty());
}
