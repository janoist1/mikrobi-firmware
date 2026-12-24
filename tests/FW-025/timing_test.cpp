#include <doctest.h>

#include "panel.hpp"

#include <string_view>
#include <vector>

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::ui;
using hal::Status;

// Frame rate, latency and the counters that report them.

namespace {
// Both captions fill two lines, so replacing one by the other repaints the whole caption area.
constexpr std::string_view captions[2]{
    "Hol volt, hol nem volt, volt egyszer egy kis robot, aki nagyon szeretett.",
    "Őszi gyíkok ugrándoznak jókedvűen, míg a WWWW MMMM hullámzik a parton."};
constexpr std::string_view transits[2]{"Kék busz 4 perc múlva indul a térről",
                                       "Következő villamos 12 perc múlva"};

// One poll per interval with a sink that finishes each strip before the next poll.
struct PolledRig : Rig {
    explicit PolledRig(std::uint64_t interval) : interval(interval) {}

    void poll() {
        next += interval;
        at(next);
        speak();
        display.poll();
    }
    // Show right after a poll, the worst moment, and poll until a frame is complete.
    std::uint64_t age_of(const VisibleState &state) {
        show(state);
        const auto presented = display.feedback().presented;
        for (int polls = 0; display.feedback().presented == presented; ++polls) {
            REQUIRE(polls < 100);
            poll();
        }
        return display.feedback().activity_age_us;
    }

    std::uint64_t interval;
    std::uint64_t next{};
};

// Every activity, and every emotion where it shows: while neutral and while speaking.
std::vector<Look> all_looks() {
    std::vector<Look> all(looks.begin(), looks.end());
    for (std::size_t i = 8; i < looks.size(); ++i) {
        all.push_back({Activity::neutral, looks[i].emotion});
    }
    return all;
}
} // namespace

TEST_CASE("speech draws ten to fifteen frames in every second") {
    // One change per second. In the hardest case, with text at the slowest stated cadence, ten
    // emotions change to every other one and back.
    for (const std::uint64_t interval : {1'000U, 5'000U}) {
        for (const bool text : {false, true}) {
            CAPTURE(interval);
            CAPTURE(text);
            PolledRig rig(interval);
            rig.settle(); // The first full repaint, 40 strips, belongs to startup.
            std::uint64_t before = rig.display.feedback().presented;
            const std::uint64_t seconds = interval == 5'000 && text ? 420 : 100;
            for (std::uint64_t second = 0; second < seconds; ++second) {
                const auto pick = second % 2 == 0 ? second / 42 : second / 2 % emotion_count;
                const auto emotion = pick == 0 ? Emotion::neutral : looks[7 + pick].emotion;
                // The change moves over the frame grid and into frames in progress.
                const auto change = second * 1'000'000 + second * 7 % 80 * 1000;
                bool shown = false;
                while (rig.next + interval <= (second + 1) * 1'000'000) {
                    if (!shown && rig.next >= change) {
                        shown = true;
                        rig.show({Activity::speaking, emotion, 1,
                                  text ? captions[second % 2] : std::string_view{}});
                    }
                    rig.poll();
                }
                const auto frames = rig.display.feedback().presented - before;
                before += frames;
                CAPTURE(second);
                CHECK(frames >= 10);
                CHECK(frames <= 15);
            }
            CHECK(rig.display.feedback().dropped == rig.display.feedback().superseded);
            rig.settle();
        }
    }
}

TEST_CASE("every new activity completes within fifty milliseconds at the stated cadence") {
    struct Mode {
        std::uint64_t interval;
        bool text;    // The caption and the badge change with the activity.
        bool transit; // The information line changes too.
    };
    const auto all = all_looks();
    for (const auto mode : {Mode{2'000, false, false}, {2'000, true, false}, {1'000, true, true}}) {
        CAPTURE(mode.interval);
        CAPTURE(mode.text);
        PolledRig rig(mode.interval);
        const auto state = [&](const Look &look, std::size_t side) {
            return VisibleState{look.activity, look.emotion,
                                static_cast<std::uint8_t>(mode.text ? 7 + side : 0),
                                mode.text ? captions[side] : std::string_view{},
                                mode.transit ? transits[side] : std::string_view{}};
        };
        rig.show(state(all[0], 0));
        rig.settle();
        unsigned waits = 0;
        // Let the frame before finish, then change at another phase of the animation each time.
        const auto wait = [&] {
            for (unsigned i = 0; i < 40 + waits * 37 % 101; ++i) {
                rig.poll();
            }
            ++waits;
        };
        // Each step goes there and back, so both directions of every pair are measured.
        for (std::size_t from = 0; from < all.size(); ++from) {
            for (std::size_t to = from + 1; to < all.size(); ++to) {
                if (all[from].activity == all[to].activity) {
                    continue;
                }
                CAPTURE(from);
                CAPTURE(to);
                rig.show(state(all[from], 0));
                wait();
                CHECK(rig.age_of(state(all[to], 1)) <= 50'000);
                wait();
                CHECK(rig.age_of(state(all[from], 0)) <= 50'000);
                wait();
            }
        }
        CHECK(rig.display.feedback().dropped == rig.display.feedback().superseded);
        rig.settle();
    }
}

TEST_CASE("an unchanged picture sends nothing and the grid survives late polls") {
    Rig rig(reference_size, 25, modern); // Its attention stands still.
    rig.show({Activity::attention});
    for (std::uint64_t t = 0; t <= 800'000; t += frame_us) {
        rig.at(t);
        rig.settle();
    }
    const auto sent = rig.panel.submitted.size();
    rig.at(880'000);
    rig.settle();
    CHECK(rig.panel.submitted.size() == sent);
    rig.show({Activity::attention, {}, 1});
    rig.at(959'999);
    rig.settle();
    CHECK(rig.panel.submitted.size() == sent);
    rig.at(960'000);
    rig.settle();
    CHECK(rig.panel.submitted.size() == sent + 1);
    CHECK(rig.display.feedback().skipped == 0);
    rig.show({Activity::attention, {}, 2});
    rig.at(960'000 + 3 * frame_us + 5);
    rig.settle();
    CHECK(rig.display.feedback().skipped == 2);
    CHECK(rig.display.feedback().redraw_age_us == 3 * frame_us + 5);
    CHECK(rig.panel.submitted.size() == sent + 2);
}

TEST_CASE("redraw age runs from the previous frame's tick to the end of this frame") {
    HeldRig rig;
    rig.show({Activity::speaking});
    rig.display.poll();
    rig.at(30'000);
    rig.drain();
    CHECK(rig.display.feedback().redraw_age_us == 30'000);
    CHECK(rig.display.feedback().transfer_observed.us == 30'000);
    CHECK(rig.display.redraw_age_us() == 30'000);
    rig.at(80'000);
    rig.speak();
    rig.display.poll();
    rig.at(97'000);
    rig.drain();
    CHECK(rig.display.feedback().redraw_age_us == 97'000);
    CHECK(rig.display.feedback().max_redraw_age_us == 97'000);
    CHECK(rig.display.feedback().transfer_observed.us == 97'000);
    CHECK(rig.display.redraw_age_us() == 17'000);
}

TEST_CASE("a slow sink that keeps moving still completes every frame it starts") {
    HeldRig rig;
    rig.show({Activity::speaking, {}, 2, "Lassú kijelző"});
    std::uint64_t now = 0;
    while (now < 20'000'000) {
        rig.display.poll();
        now += 90'000; // Just inside the limit for one strip.
        rig.at(now);
        if (rig.panel.busy != 0) {
            rig.release();
        }
    }
    const auto &feedback = rig.display.feedback();
    CHECK(feedback.dropped == 0);
    CHECK(feedback.presented > 5);
    CHECK(feedback.skipped > 100);
    CHECK(feedback.max_redraw_age_us >= 40 * 90'000);
    rig.display.poll();
    rig.drain();
}

TEST_CASE("a new activity goes first between strips and measures its age") {
    HeldRig rig;
    rig.show({Activity::sleeping});
    rig.display.poll();
    rig.drain();
    rig.at(80'000);
    rig.show({Activity::sleeping, {}, 3, "Két sor szöveg, ami több csíkot kér a kijelzőtől"});
    rig.display.poll();
    REQUIRE(rig.panel.busy == 1);
    const auto before = rig.panel.submitted.size();
    rig.at(90'000);
    rig.show({Activity::attention, {}, 3});
    rig.display.poll();
    CHECK(rig.panel.submitted.size() == before); // The strip on the bus finishes first.
    rig.at(91'000);
    rig.release();
    rig.display.poll();
    CHECK(rig.display.feedback().superseded == 1);
    CHECK(rig.display.feedback().dropped == 1);
    CHECK(rig.panel.submitted.back().operation.generation.value == 3);
    rig.at(97'000);
    rig.drain();
    CHECK(rig.panel.pixels == rig.expected(91'000));
    CHECK(rig.display.feedback().activity_age_us == 7'000);
    CHECK(rig.display.feedback().max_activity_age_us == 7'000);
    rig.at(171'000);
    rig.display.poll();
    rig.drain();
    CHECK(rig.display.feedback().activity_age_us == 7'000);
}

TEST_CASE("each activity is measured by the first frame that contains it") {
    HeldRig rig;
    rig.at(5'000);
    rig.show({Activity::attention});
    rig.display.poll();
    rig.show({Activity::listening}); // Same clock reading as the frame.
    rig.at(9'000);
    while (rig.display.feedback().presented == 0) {
        rig.release();
        if (rig.display.feedback().presented == 0) {
            rig.display.poll();
        }
    }
    CHECK(rig.display.feedback().activity_age_us == 4'000); // Of attention, not listening.
    rig.at(11'000);
    rig.display.poll();
    rig.drain();
    CHECK(rig.display.feedback().presented == 2);
    CHECK(rig.display.feedback().activity_age_us == 6'000);
    CHECK(rig.panel.pixels == rig.expected(11'000));
}

TEST_CASE("activity age counts from the oldest change that was never shown") {
    HeldRig rig;
    rig.panel.refuse = Status::busy;
    for (unsigned i = 0; i < 10; ++i) {
        rig.at(1000 + i * 30'000);
        rig.show({i % 2 == 0 ? Activity::attention : Activity::listening});
        rig.display.poll();
    }
    CHECK(rig.display.feedback().activity_age_us == 0);
    CHECK(rig.display.feedback().skipped == 0);
    rig.panel.refuse = Status::ok;
    rig.at(281'000);
    rig.show({Activity::thinking});
    rig.display.poll();
    rig.drain();
    CHECK(rig.display.feedback().activity_age_us == 280'000);
}

TEST_CASE("ticks lost to a slow sink count even when a new activity ends the wait") {
    HeldRig rig;
    rig.show({Activity::speaking});
    rig.display.poll();
    for (std::uint64_t t = 90'000; t <= 270'000; t += 90'000) {
        rig.at(t);
        rig.release();
        rig.display.poll();
    }
    rig.at(330'000);
    while (rig.display.feedback().presented == 0) {
        rig.release();
        if (rig.display.feedback().presented == 0) {
            rig.display.poll();
        }
    }
    CHECK(rig.display.feedback().skipped == 0);
    rig.show({Activity::attention});
    rig.display.poll();
    CHECK(rig.display.feedback().skipped == 3); // 80, 160 and 240 ms. This frame serves 320 ms.
    rig.drain();
}

TEST_CASE("constant switching still presents complete frames") {
    HeldRig rig;
    std::uint64_t now = 0;
    for (unsigned i = 0; i < 2000; ++i) {
        now += 1000;
        rig.at(now);
        rig.show({i % 2 == 0 ? Activity::listening : Activity::thinking});
        if (rig.panel.busy != 0) {
            rig.release();
        }
        rig.display.poll();
    }
    CHECK(rig.display.feedback().presented > 20);
    CHECK(rig.display.feedback().dropped == 0);
    rig.drain();
}
