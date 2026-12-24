#include <doctest.h>

#include "panel.hpp"

#include <algorithm>
#include <array>
#include <set>

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::ui;

// The two faces, and changing between them.

namespace {
constexpr hal::MonotonicTime ms(std::uint64_t value) { return {value * 1000}; }

Eyes classic_eyes(const VisibleState &state, std::uint32_t seed = 25) {
    Eyes eyes(reference_size, seed, classic);
    eyes.update(state, ms(0));
    return eyes;
}
int eye_height(const Eyes &eyes, std::uint64_t at_ms) {
    return eyes.scene(ms(at_ms))[left_eye].shapes[0].box.height;
}
std::array<int, 7> bars(const Eyes &eyes, std::uint64_t at_ms) {
    std::array<int, 7> heights{};
    const auto scene = eyes.scene(ms(at_ms));
    for (std::size_t i = 0; i < heights.size(); ++i) {
        heights[i] = scene[mark].shapes[i].box.height;
    }
    return heights;
}
} // namespace

TEST_CASE("the first face is the classic one with the modern mouth and colors") {
    CHECK(Style{} == Style{EyeStyle::classic, MouthStyle::modern, Palette::modern});
    CHECK(EyesConfig{}.style == Style{});
}

TEST_CASE("every combination has its own picture and the choices are independent") {
    std::set<std::uint64_t> seen;
    for (const auto &style : styles) {
        Eyes eyes(reference_size, 25, style);
        eyes.update({Activity::speaking, Emotion::happy}, ms(0));
        eyes.sound(200, ms(0));
        const auto scene = eyes.scene(ms(900));
        seen.insert(Panel::hash_of(picture(scene, reference_size)));
        CHECK((scene[left_eye].shapes[0].kind == Kind::eye) == (style.eyes == EyeStyle::classic));
        CHECK((scene[mark].shapes[6].kind != Kind::none) == (style.mouth == MouthStyle::classic));
    }
    CHECK(seen.size() == styles.size());
}

TEST_CASE("dirty strips equal a full repaint in every combination") {
    Rig rig;
    std::uint64_t now = 0;
    for (const auto &style : styles) {
        rig.dress(style);
        for (unsigned step = 0; step < looks.size() * 6; ++step) {
            now += frame_us;
            rig.at(now);
            if (step % 6 == 0) {
                const auto &look = looks[step / 6];
                rig.show({look.activity, look.emotion});
            }
            rig.speak();
            rig.settle();
            REQUIRE(rig.panel.pixels == rig.expected(now));
        }
        rig.panel.submitted.erase(rig.panel.submitted.begin(), rig.panel.submitted.end() - 1);
    }
    CHECK(rig.display.feedback().dropped == 0);
}

TEST_CASE("a switch while speaking repaints everything and the voice goes on") {
    Rig rig;
    rig.show({Activity::speaking, Emotion::happy, 0, "Szia!"});
    std::uint64_t now = 0;
    const auto frame = [&] {
        now += frame_us;
        rig.at(now);
        rig.speak();
        const auto before = rig.panel.submitted.size();
        rig.settle();
        REQUIRE(rig.panel.pixels == rig.expected(now));
        return rig.panel.submitted.size() - before;
    };
    for (int i = 0; i < 10; ++i) {
        frame();
    }
    const auto full = std::size_t{40}; // Strips of a whole screen.
    CHECK(frame() < full);
    for (const auto &style : styles) {
        const bool other = !(rig.twin.style() == style);
        rig.dress(style);
        CHECK((frame() == full) == other);
        CHECK(frame() < full);
    }
}

TEST_CASE("a switch in the middle of a frame shows in the next one") {
    HeldRig rig;
    rig.show({Activity::speaking});
    rig.display.poll();
    REQUIRE(rig.panel.busy == 1);
    rig.dress(modern); // The frame with the style before is on its way to the panel.
    rig.drain();
    rig.at(frame_us);
    rig.display.poll();
    rig.drain();
    CHECK(rig.panel.pixels == rig.expected(frame_us));
}

TEST_CASE("classic eyes blink where a frame catches it and stay open in between") {
    for (const std::uint32_t seed : {0U, 1U, 25U, 0xffffffffU}) {
        const auto eyes = classic_eyes({Activity::attention}, seed);
        const int open = eye_height(eyes, 900);
        for (std::uint64_t window = 0; window < 20; ++window) {
            for (std::uint64_t t = window * 4200 + (window == 0 ? 700 : 0);
                 t < window * 4200 + 1000; t += 20) {
                CHECK(eye_height(eyes, t) == open);
            }
            for (std::uint64_t offset = 0; offset < 80; offset += 7) {
                int lowest = open;
                for (std::uint64_t t = window * 4200 + 1000 + offset; t < (window + 1) * 4200;
                     t += 80) {
                    lowest = std::min(lowest, eye_height(eyes, t));
                }
                CHECK(lowest <= open / 3);
            }
        }
    }
}

TEST_CASE("a classic eye closes to become another form and else moves on without a jump") {
    auto eyes = classic_eyes({Activity::speaking, Emotion::surprised});
    const int before = eye_height(eyes, 900);
    eyes.update({Activity::speaking, Emotion::laughing}, ms(900));
    CHECK(eye_height(eyes, 900) == before);
    CHECK(eyes.scene(ms(1000))[left_eye].shapes[0].kind == Kind::eye);
    CHECK(eye_height(eyes, 1000) < before / 4);
    CHECK(eyes.scene(ms(1100))[left_eye].shapes[0].kind == Kind::arch);

    // From every look to every other one, a few times faster than any change takes.
    std::uint64_t now = 0;
    for (std::size_t from = 0; from < looks.size(); ++from) {
        for (std::size_t to = 0; to < looks.size(); ++to) {
            for (const auto look : {looks[from], looks[to]}) {
                now += 130;
                const auto old = eyes.scene(ms(now))[right_eye].shapes[0];
                eyes.update({look.activity, look.emotion}, ms(now));
                const auto &next = eyes.scene(ms(now))[right_eye].shapes[0];
                CHECK(std::abs(old.box.height - next.box.height) <= 2);
                CHECK(std::abs(old.box.x - next.box.x) <= 2);
            }
        }
    }
}

TEST_CASE("the classic mouth follows the voice and never the time") {
    auto eyes = classic_eyes({Activity::speaking});
    const auto closed = bars(eyes, 0);
    CHECK(std::count(closed.begin(), closed.end(), closed[0]) == 7);
    for (std::uint64_t t = 0; t < 5000; t += 80) {
        CHECK(bars(eyes, t) == closed);
    }
    eyes.sound(255, ms(5000));
    const auto loud = bars(eyes, 5000);
    CHECK(loud[3] > 2 * closed[3]);
    CHECK(loud[3] > loud[0]);
    CHECK(bars(eyes, 7000) == loud);
    eyes.sound(0, ms(7000));
    CHECK(bars(eyes, 7000) == loud);
    CHECK(bars(eyes, 7000 + Eyes::close_ms) == closed);
}
