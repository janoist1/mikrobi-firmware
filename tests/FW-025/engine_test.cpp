#include <doctest.h>

#include "panel.hpp"

#include <array>
#include <cstdlib>
#include <set>
#include <string>

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::ui;
using hal::MonotonicTime;

namespace {

constexpr MonotonicTime ms(std::uint64_t value) { return {value * 1000}; }

bool same_scene(const Scene &left, const Scene &right) {
    for (std::size_t i = 0; i < region_count; ++i) {
        if (!empty(changed(left[i], right[i]))) {
            return false;
        }
    }
    return true;
}

bool overlap(Rect a, Rect b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height &&
           b.y < a.y + a.height;
}

Eyes shown(const VisibleState &state, Geometry size = reference_size, std::uint32_t seed = 25,
           const Style &style = {}) {
    Eyes eyes(size, seed, style);
    eyes.update(state, ms(0));
    return eyes;
}

int eye_height(const Eyes &eyes, std::uint64_t at_ms) {
    return eyes.scene(ms(at_ms))[left_eye].shapes[0].box.height;
}

std::string label(const Line &line) {
    static constexpr std::string_view signs = "0123456789+";
    std::string result;
    for (std::size_t i = 0; i < line.size; ++i) {
        for (const auto sign : signs) {
            if (decode_text({&sign, 1}).glyphs[0] == line.glyphs[i]) {
                result += sign;
            }
        }
    }
    return result;
}

} // namespace

TEST_CASE("every activity and emotion has its own picture") {
    std::set<std::uint64_t> seen;
    for (const auto &look : looks) {
        const auto eyes = shown({look.activity, look.emotion});
        const auto pixels = picture(eyes.scene(ms(800)), reference_size);
        CHECK(std::count(pixels.begin(), pixels.end(), 0) > 0);
        CHECK(std::count(pixels.begin(), pixels.end(), 0) <
              static_cast<std::ptrdiff_t>(pixels.size()));
        seen.insert(Panel::hash_of(pixels));
    }
    CHECK(seen.size() == looks.size());
}

TEST_CASE("a new activity is visible in its first frame, or with one color for all in its second") {
    for (const auto &before : looks) {
        for (const auto &after : looks) {
            if (before.activity == after.activity) {
                continue;
            }
            for (const auto style : {classic, modern}) {
                if (style == classic && before.activity == Activity::attention &&
                    after.activity == Activity::neutral) {
                    continue; // The classic start of attention is one jump that ends as neutral.
                }
                auto eyes = shown({before.activity, before.emotion}, reference_size, 25, style);
                const auto old = eyes.scene(ms(3000));
                CHECK(eyes.update({after.activity, after.emotion}, ms(3000)));
                CHECK_FALSE(same_scene(old, eyes.scene(ms(style == modern ? 3000 : 3080))));
            }
        }
    }
}

TEST_CASE("wire emotions resolve and unknown names stay neutral") {
    constexpr std::array<std::string_view, emotion_count> wire{
        "neutral", "happy",       "laughing",  "funny",     "sad",      "angry",   "crying",
        "loving",  "embarrassed", "surprised", "shocked",   "thinking", "winking", "cool",
        "relaxed", "delicious",   "kissy",     "confident", "sleepy",   "silly",   "confused"};
    for (std::size_t i = 0; i < wire.size(); ++i) {
        CAPTURE(wire[i]);
        CHECK(emotion_named(wire[i]) == static_cast<Emotion>(i));
    }
    CHECK(emotion_named("dont_understand") == Emotion::confused);
    for (const std::string_view name : {"neutral", "", "Happy", "happ", "happyy", "x-new_1"}) {
        CHECK(emotion_named(name) == Emotion::neutral);
    }
}

TEST_CASE("an emotion shows while neutral or speaking and never hides another activity") {
    for (const auto &look : looks) {
        const bool expressive =
            look.activity == Activity::neutral || look.activity == Activity::speaking;
        CHECK(same_scene(shown({look.activity, Emotion::happy}).scene(ms(700)),
                         shown({look.activity, Emotion::sad}).scene(ms(700))) != expressive);
    }
}

TEST_CASE("regions are disjoint and hold every shape on any panel") {
    const std::string words(300, 'M');
    for (const auto size :
         {Geometry{96, 80}, Geometry{97, 81}, Geometry{128, 160}, Geometry{160, 128},
          reference_size, Geometry{240, 296}, Geometry{320, 240}, Geometry{96, 2048},
          Geometry{2048, 80}, Geometry{2048, 2048}}) {
        CAPTURE(size.width);
        CAPTURE(size.height);
        REQUIRE(supported(size));
        const auto layout = layout_for(size);
        for (std::size_t i = 0; i < region_count; ++i) {
            CHECK_FALSE(empty(layout.regions[i]));
            CHECK(contains(layout.screen, layout.regions[i]));
            for (std::size_t j = 0; j < i; ++j) {
                CHECK_FALSE(overlap(layout.regions[i], layout.regions[j]));
            }
        }
        for (std::size_t n = 0; n < looks.size() * styles.size(); ++n) {
            const auto &look = looks[n % looks.size()];
            auto eyes = shown({look.activity, look.emotion, 255, words, words}, size, 25,
                              styles[n / looks.size()]);
            for (std::uint64_t t = 0; t < 12'000; t += 370) {
                eyes.sound(static_cast<std::uint8_t>(t), ms(t));
                const auto scene = eyes.scene(ms(t));
                for (std::size_t i = 0; i < region_count; ++i) {
                    for (const auto &shape : scene[i].shapes) {
                        CHECK(contains(layout.regions[i], shape.box));
                    }
                    for (const auto &line : scene[i].lines) {
                        CHECK(contains(layout.regions[i], line.box()));
                    }
                }
            }
        }
    }
    for (const auto size : {Geometry{95, 80}, Geometry{96, 79}, Geometry{0, 0}, Geometry{2049, 200},
                            Geometry{200, 2049}}) {
        CHECK_FALSE(supported(size));
    }
}

TEST_CASE("the reserved line changes with its own text only") {
    const auto reserved = layout_for(reference_size).regions[transit];
    CHECK(reserved.width >= reference_size.width * 9 / 10);
    const auto cut = [reserved](const Scene &scene) {
        Picture pixels(static_cast<std::size_t>(reserved.width * reserved.height));
        paint(scene, reserved, pixels.data());
        return pixels;
    };
    const std::string words(300, 'g');
    const Picture blank(static_cast<std::size_t>(reserved.width * reserved.height));
    const auto idle = cut(shown({Activity::neutral, {}, 0, {}, "7-es busz 5 perc"}).scene(ms(0)));
    CHECK(idle != blank);
    for (const auto &look : looks) {
        for (std::uint64_t t = 0; t < 6000; t += 330) {
            VisibleState state{look.activity, look.emotion, 12, words, {}};
            CHECK(cut(shown(state).scene(ms(t))) == blank);
            state.transit = "7-es busz 5 perc";
            CHECK(cut(shown(state).scene(ms(t))) == idle);
        }
    }
}

TEST_CASE("each window has one seeded blink that a frame tick always catches") {
    for (const std::uint32_t seed : {0U, 1U, 25U, 0xffffffffU}) {
        const auto eyes = shown({Activity::listening}, reference_size, seed, modern);
        const int open = eye_height(eyes, 400);
        for (std::uint64_t window = 0; window < 20; ++window) {
            int falls = 0;
            int lowest = open;
            int before = open;
            for (std::uint64_t t = std::max<std::uint64_t>(window * 4200, 400);
                 t < (window + 1) * 4200; t += 4) {
                const int height = eye_height(eyes, t);
                falls += height < before && before == open ? 1 : 0;
                CHECK((height == open || t % 4200 >= 1000));
                lowest = std::min(lowest, height);
                before = height;
            }
            CHECK(falls == 1);
            CHECK(lowest <= open / 16);
        }
        for (std::uint64_t offset = 0; offset < 80; ++offset) {
            int lowest = open;
            for (std::uint64_t t = 400 + offset; t < 4200; t += 80) {
                lowest = std::min(lowest, eye_height(eyes, t));
            }
            CHECK(lowest <= open / 4);
        }
    }
    const auto asleep = shown({Activity::sleeping}, reference_size, 25, modern);
    for (std::uint64_t t = 300; t < 60'000; t += 80) {
        CHECK(eye_height(asleep, t) == eye_height(asleep, 300));
    }
}

namespace {
int mouth(const Eyes &eyes, std::uint64_t t) {
    return eyes.scene(ms(t))[mark].shapes[0].box.height;
}
} // namespace

TEST_CASE("the mouth opens with the voice at once and closes a little slower") {
    auto eyes = shown({Activity::speaking}, reference_size, 25, modern);
    const int closed = mouth(eyes, 0);
    for (std::uint64_t t = 0; t < 5000; t += 80) {
        CHECK(mouth(eyes, t) == closed); // Time alone never moves it.
    }
    int before = closed;
    constexpr std::array<std::uint8_t, 4> louder{60, 120, 180, 255};
    for (const auto level : louder) { // Wider, and without a delay.
        eyes.sound(level, ms(5000));
        CHECK(mouth(eyes, 5000) > before);
        before = mouth(eyes, 5000);
    }
    CHECK(before == eyes.layout().regions[mark].height);
    CHECK(mouth(eyes, 6000) == before); // As long as the voice stays.
    eyes.sound(0, ms(6000));
    CHECK(mouth(eyes, 6000) == before);
    CHECK(mouth(eyes, 6080) < before);
    CHECK(mouth(eyes, 6080) > closed);
    CHECK(mouth(eyes, 6000 + Eyes::close_ms) == closed);
}

TEST_CASE("the mouth is the same however often it hears of the voice") {
    auto often = shown({Activity::speaking});
    auto rarely = shown({Activity::speaking});
    const std::array<std::uint8_t, 6> levels{200, 0, 90, 255, 30, 0};
    for (std::uint64_t t = 0; t < 1200; ++t) {
        const auto level = levels[t / 200];
        often.sound(level, ms(t));
        if (t % 200 == 0) {
            rarely.sound(level, ms(t));
        }
        CHECK(std::abs(mouth(often, t) - mouth(rarely, t)) <= 1);
    }
}

TEST_CASE("a short peak between two frames still opens the mouth") {
    auto eyes = shown({Activity::speaking}, reference_size, 25, modern);
    const int closed = mouth(eyes, 0);
    eyes.sound(255, ms(10));
    eyes.sound(0, ms(20));
    CHECK(mouth(eyes, 80) > 2 * closed);
}

TEST_CASE("changing the emotion midway continues from the current pose") {
    auto eyes = shown({Activity::speaking, Emotion::surprised}, reference_size, 25, modern);
    const int wide = eye_height(eyes, 500);
    eyes.update({Activity::speaking, Emotion::laughing}, ms(500));
    CHECK(eye_height(eyes, 500) == wide);
    const int midway = eye_height(eyes, 620);
    CHECK(midway < wide);
    CHECK_FALSE(eyes.update({Activity::speaking, Emotion::surprised}, ms(620)));
    CHECK(eye_height(eyes, 620) == midway);
    CHECK(eye_height(eyes, 860) == wide);
    CHECK(eye_height(eyes, 0) == midway); // An earlier time shows the start of the update.
}

TEST_CASE("caption pages show every word once and the last page stays") {
    const std::string source = "Egyszer volt, hol nem volt, az üveghegyen is túl élt egy kíváncsi "
                               "kis robot, aki minden este új mesét kért a barátaitól.";
    const auto text = decode_text(source);
    const auto space = decode_text("a b").glyphs[1];
    auto eyes = shown({Activity::speaking, {}, 0, source});
    std::vector<std::uint8_t> read;
    Layer page{};
    std::uint64_t turned = 0;
    for (std::uint64_t t = 0; t < 60'000; t += 80) {
        // Repeating the same state must not restart the page or the animation.
        CHECK_FALSE(eyes.update({Activity::speaking, {}, 0, source}, ms(t)));
        const auto next = eyes.scene(ms(t))[caption];
        if (empty(changed(page, next))) {
            continue;
        }
        CHECK((t == 0 || t - turned >= 600 + 60 * 20));
        turned = t;
        page = next;
        for (const auto &line : page.lines) {
            if (line.size != 0) {
                read.insert(read.end(), line.glyphs.begin(), line.glyphs.begin() + line.size);
                read.push_back(space);
            }
        }
    }
    read.pop_back();
    CHECK(read.size() == text.size);
    CHECK(std::equal(read.begin(), read.end(), text.glyphs.begin()));
    CHECK(turned < 12'000);
    CHECK(page.lines[0].size != 0);
    eyes.update({Activity::speaking, {}, 0, "Kész"}, ms(60'000));
    CHECK(eyes.scene(ms(60'000))[caption].lines[0].size == 4);
    eyes.update({Activity::speaking}, ms(60'000));
    CHECK(eyes.scene(ms(60'000))[caption].lines[0].size == 0);
}

TEST_CASE("the job badge counts to nine and hides at zero") {
    struct Case {
        std::uint8_t jobs{};
        std::string_view label{};
    };
    for (const auto &entry : {Case{1, "1"}, Case{9, "9"}, Case{10, "9+"}, Case{255, "9+"}}) {
        const auto layer = shown({Activity::neutral, {}, entry.jobs}).scene(ms(0))[badge];
        CHECK(label(layer.lines[0]) == entry.label);
        CHECK(layer.shapes[0].kind == Kind::rounded);
    }
    CHECK(empty(changed(shown({}).scene(ms(0)) [badge], Layer {})));
}

TEST_CASE("any split of the screen paints the same picture") {
    for (const auto &look : looks) {
        const auto scene =
            shown({look.activity, look.emotion, 3, "Szép estét, őrült világ!", "4-es"})
                .scene(ms(900));
        const auto whole = picture(scene, reference_size);
        for (const auto step : {std::array{37, 11}, std::array{296, 1}, std::array{5, 240}}) {
            Picture joined(whole.size());
            for (int y = 0; y < reference_size.height; y += step[1]) {
                for (int x = 0; x < reference_size.width; x += step[0]) {
                    const Rect area{x, y, std::min(step[0], reference_size.width - x),
                                    std::min(step[1], reference_size.height - y)};
                    Picture part(static_cast<std::size_t>(area.width * area.height));
                    paint(scene, area, part.data());
                    for (int row = 0; row < area.height; ++row) {
                        std::copy_n(part.begin() + row * area.width, area.width,
                                    joined.begin() + (y + row) * reference_size.width + x);
                    }
                }
            }
            CHECK(joined == whole);
        }
    }
}
