#include <doctest.h>

#include "panel.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::ui;
using hal::Status;

// Frame rate, latency and the counters that report them.

TEST_CASE("speech draws ten to fifteen frames in every second") {
    // One poll per interval, up to the slowest cadence that the header allows.
    for (const std::uint64_t interval : {1'000U, 5'000U, 7'000U, 10'000U}) {
        CAPTURE(interval);
        Rig rig;
        rig.settle(); // The first full repaint, 40 strips, belongs to startup.
        std::uint64_t now = 0;
        std::uint64_t before = rig.display.feedback().presented;
        for (std::uint64_t second = 0; second < 21; ++second) {
            // A new sentence with its emotion every three seconds.
            if (second % 3 == 0) {
                rig.show({Activity::speaking, looks[8 + second / 3 % 9].emotion, 1,
                          second % 2 == 0 ? "Hol volt, hol nem volt, volt egyszer egy kis robot."
                                          : "A kis robot egy nagy erdő szélén lakott."});
            }
            for (; now < (second + 1) * 1'000'000; now += interval) {
                rig.at(now);
                rig.display.poll();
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

TEST_CASE("a new activity completes within fifty milliseconds at a four millisecond cadence") {
    for (const auto before : {Activity::neutral, Activity::speaking, Activity::sleeping}) {
        for (std::uint64_t phase = 0; phase < 80; phase += 4) {
            Rig rig;
            rig.show({before});
            std::uint64_t now = 0;
            for (; now <= 2'000'000 + phase * 1000; now += 4'000) {
                rig.at(now);
                rig.display.poll();
            }
            // Right after a poll, the worst moment.
            rig.show({Activity::attention});
            const auto presented = rig.display.feedback().presented;
            for (; rig.display.feedback().presented == presented; now += 4'000) {
                REQUIRE(now < 3'000'000);
                rig.at(now);
                rig.display.poll();
            }
            rig.settle();
            CHECK(rig.display.feedback().activity_age_us <= 50'000);
        }
    }
}

TEST_CASE("an unchanged picture sends nothing and the grid survives late polls") {
    Rig rig;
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
