#include <doctest.h>

#include "panel.hpp"

#include <numeric>

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::ui;
using hal::Status;

namespace {

// A rig whose transfers wait for the test.
struct HeldRig : Rig {
    explicit HeldRig(Geometry size = reference_size) : Rig(size) { panel.automatic = false; }

    void release(Status status = Status::ok, std::uint32_t missing = 0) {
        panel.release(panel.submitted.size() - 1, status, missing);
    }
    // Finish the frame in progress one strip at a time.
    void drain() {
        for (int i = 0; i < 400 && !display.drained(); ++i) {
            if (panel.busy != 0) {
                release();
            }
            display.poll();
        }
        REQUIRE(display.drained());
    }
};

} // namespace

TEST_CASE("dirty strips keep the panel equal to a full repaint") {
    for (const auto size : {reference_size, Geometry{97, 81}, Geometry{240, 320}}) {
        Rig rig(size);
        std::uint64_t now = 0;
        for (unsigned step = 0; step < 600; ++step) {
            now += frame_us;
            rig.at(now);
            if (step % 7 == 0) {
                const auto &look = looks[step / 7 % looks.size()];
                rig.show({look.activity, look.emotion, static_cast<std::uint8_t>(step % 13),
                          step % 3 == 0 ? "Hosszú, őszi mese a városi villamosról." : "",
                          step % 5 == 0 ? "6-os 2 perc" : ""});
            }
            rig.settle();
            REQUIRE(rig.panel.pixels == rig.expected(now));
            REQUIRE(rig.panel.hash == Panel::hash_of(rig.panel.pixels));
        }
        const auto &all = rig.panel.submitted;
        const auto sent = std::accumulate(
            all.begin(), all.end(), std::size_t{0}, [](std::size_t sum, const auto &transfer) {
                return sum + std::size_t{transfer.strip.width} * transfer.strip.height;
            });
        CHECK(sent < rig.panel.pixels.size() * 600 / 4);
        CHECK(rig.display.feedback().dropped == 0);
    }
}

TEST_CASE("speech draws ten to fifteen frames in every second") {
    // Owner poll intervals, including ones that do not divide the frame period.
    for (const std::uint64_t interval : {1'000U, 7'000U, 10'000U, 33'000U, 66'000U}) {
        CAPTURE(interval);
        Rig rig;
        rig.show({Activity::speaking, Emotion::happy});
        rig.settle();
        std::uint64_t before = rig.display.feedback().presented;
        std::uint64_t now = 0;
        for (std::uint64_t second = 1; second <= 20; ++second) {
            while (now + interval < second * 1'000'000) {
                now += interval;
                rig.at(now);
                rig.settle();
            }
            const auto frames = rig.display.feedback().presented - before;
            before += frames;
            CHECK(frames >= 10);
            CHECK(frames <= 15);
        }
        CHECK(rig.display.feedback().skipped == 0);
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

TEST_CASE("each poll touches the port once and submits at most one strip") {
    HeldRig rig;
    rig.show({Activity::speaking, {}, 1, "Szia"});
    rig.display.poll();
    CHECK(rig.panel.polls == 1);
    CHECK(rig.panel.submitted.size() == 1);
    for (int i = 0; i < 5; ++i) {
        rig.display.poll();
    }
    CHECK(rig.panel.polls == 6);
    CHECK(rig.panel.submitted.size() == 1);
    rig.release();
    CHECK(rig.panel.submitted.size() == 1); // Never submit from the callback.
    rig.display.poll();
    CHECK(rig.panel.submitted.size() == 2);
    rig.drain();
    CHECK(rig.panel.pixels == rig.expected(0));

    Rig prompt; // A sink that finishes at once must not make a poll longer either.
    prompt.show({Activity::speaking});
    for (unsigned i = 1; i <= 30; ++i) {
        prompt.display.poll();
        CHECK(prompt.panel.polls == i);
        CHECK(prompt.panel.submitted.size() == i);
    }
    prompt.settle();
}

TEST_CASE("a stalled sink leaves capture free and its strip expires at equality") {
    HeldRig rig;
    AudioFixture audio;
    rig.show({Activity::listening});
    rig.display.poll();
    const auto held = rig.pool[rig.panel.submitted[0].strip.pixels.handle.slot];
    for (unsigned i = 1; i <= 8; ++i) {
        rig.at(i * 10'000);
        rig.display.poll();
        const auto request = make_request(1, i, 1'000'000);
        audio.clock.set(rig.clock.now().us);
        REQUIRE(audio.submit(request, 0) == Status::ok);
        audio.capture.complete(request.operation, {i * Pool::frames});
        audio.capture.poll();
        REQUIRE(audio.events.count == i);
        CHECK(audio.events.values[i - 1].transfer.result.status == Status::ok);
    }
    rig.at(99'999);
    rig.display.poll();
    CHECK(rig.display.feedback().dropped == 0);
    CHECK(rig.display.redraw_age_us() == 99'999);
    rig.at(100'000);
    rig.display.poll();
    CHECK(rig.panel.retired.value == 1);
    CHECK(rig.display.feedback().late == 1);
    CHECK(rig.display.feedback().dropped == 1);
    // The next frame uses the other slot. The device may still read the first one.
    REQUIRE(rig.panel.submitted.size() == 2);
    CHECK(rig.panel.submitted[1].strip.pixels.handle.slot !=
          rig.panel.submitted[0].strip.pixels.handle.slot);
    CHECK(rig.display.in_flight() == 2);
    rig.at(200'000);
    rig.display.poll();
    CHECK(rig.display.feedback().late == 2);
    CHECK(rig.display.feedback().refused == 1);
    CHECK(rig.panel.submitted.size() == 2);
    CHECK(rig.pool[rig.panel.submitted[0].strip.pixels.handle.slot] == held);
    CHECK(rig.display.redraw_age_us() == 200'000);
    rig.panel.release(0, Status::cancelled);
    CHECK(rig.display.in_flight() == 1);
    rig.panel.release(1, Status::ok);
    CHECK(rig.display.drained());
    CHECK(rig.display.feedback().presented == 0);

    // The grid starts at zero, so 960 ms is the tick that a poll at one second draws.
    rig.at(1'000'000);
    rig.display.poll();
    rig.drain();
    CHECK(rig.display.feedback().presented == 1);
    CHECK(rig.display.feedback().redraw_age_us == 1'000'000);
    CHECK(rig.panel.pixels == rig.expected(960'000));
}

TEST_CASE("a success observed at the limit is late and just before it counts") {
    for (const std::uint64_t at : {99'999U, 100'000U}) {
        HeldRig rig({96, 80});
        rig.show({Activity::neutral});
        rig.display.poll();
        rig.at(at);
        rig.release();
        const bool late = at == 100'000;
        CHECK(rig.display.feedback().late == (late ? 1 : 0));
        CHECK(rig.display.feedback().dropped == (late ? 1 : 0));
        CHECK(rig.display.in_flight() == 0);
        rig.display.poll();
        rig.drain();
    }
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

TEST_CASE("any failed transfer is repainted completely") {
    enum class Fault { io, brief, timeout, refusal, immediate_timeout };
    for (const auto fault :
         {Fault::io, Fault::brief, Fault::timeout, Fault::refusal, Fault::immediate_timeout}) {
        CAPTURE(static_cast<int>(fault));
        HeldRig rig;
        rig.show({Activity::speaking, Emotion::happy, 1, "Első mondat", "4-es"});
        rig.display.poll();
        rig.drain();
        std::uint64_t now = 0;
        // Break a strip of each later frame in turn, then let one frame through.
        for (unsigned round = 0; round < 12; ++round) {
            now += frame_us;
            rig.at(now);
            rig.show({Activity::speaking, round % 2 == 0 ? Emotion::sad : Emotion::angry,
                      static_cast<std::uint8_t>(round), round % 3 == 0 ? "Más" : "Szöveg"});
            const auto dropped = rig.display.feedback().dropped;
            rig.display.poll();
            for (unsigned strip = 0; strip < round % 4; ++strip) {
                rig.release();
                rig.display.poll();
            }
            REQUIRE(rig.panel.busy == 1);
            if (fault == Fault::refusal || fault == Fault::immediate_timeout) {
                rig.panel.refuse = fault == Fault::refusal ? Status::busy : Status::timed_out;
                rig.release();
                rig.display.poll();
                rig.panel.refuse = Status::ok;
            } else if (fault == Fault::brief) {
                rig.release(Status::ok, 2);
            } else {
                rig.release(fault == Fault::io ? Status::io_error : Status::timed_out);
            }
            CHECK(rig.display.feedback().dropped == dropped + 1);
            CHECK(rig.display.drained());
            now += frame_us;
            rig.at(now);
            rig.display.poll();
            rig.drain();
            REQUIRE(rig.panel.pixels == rig.expected(now));
        }
        const auto &feedback = rig.display.feedback();
        const bool late = fault == Fault::timeout || fault == Fault::immediate_timeout;
        CHECK(feedback.late == (late ? 12 : 0));
        CHECK(feedback.refused == (fault == Fault::refusal ? 12 : 0));
        CHECK(feedback.dropped == 12);
    }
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

TEST_CASE("a change during a frame is not reported as shown by that frame") {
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
    CHECK(rig.display.feedback().activity_age_us == 0);
    rig.at(11'000);
    rig.display.poll();
    rig.drain();
    CHECK(rig.display.feedback().presented == 2);
    CHECK(rig.display.feedback().activity_age_us == 6'000);
    CHECK(rig.panel.pixels == rig.expected(11'000));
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

TEST_CASE("pause fences the frame and resume repaints the whole screen") {
    HeldRig rig;
    rig.show({Activity::speaking});
    rig.display.poll();
    rig.drain();
    rig.at(80'000);
    rig.display.poll();
    rig.display.pause();
    rig.display.pause();
    CHECK(rig.panel.retired.value == 2);
    CHECK_FALSE(rig.display.drained());
    rig.release(Status::cancelled);
    CHECK(rig.display.drained());
    CHECK(rig.display.feedback().dropped == 1);
    rig.at(3'000'000);
    rig.show({Activity::listening, {}, 1});
    const auto paused = rig.panel.submitted.size();
    rig.display.poll();
    CHECK(rig.panel.submitted.size() == paused);
    // Another owner drew over the panel meanwhile.
    std::fill(rig.panel.pixels.begin(), rig.panel.pixels.end(), std::uint16_t{0x5555});
    rig.display.resume();
    rig.display.poll();
    rig.drain();
    CHECK(rig.panel.pixels == rig.expected(3'000'000));
    CHECK(rig.display.feedback().max_redraw_age_us == 0); // The pause does not count.
    const auto sent = rig.panel.submitted.size();
    rig.display.resume(); // Without a pause this is no reason to repaint.
    rig.display.poll();
    CHECK(rig.panel.submitted.size() == sent);
}

TEST_CASE("foreign and repeated completions change nothing") {
    HeldRig rig;
    rig.show({Activity::neutral});
    rig.display.poll();
    auto &first = rig.panel.submitted[0];
    const auto real = first;
    first.strip.pixels.handle.pool = eyes_pool + 1;
    rig.panel.release(0, Status::ok);
    first = real;
    first.operation.sequence = 2;
    rig.panel.release(0, Status::ok);
    first = real;
    first.operation.generation.value = 0;
    rig.panel.release(0, Status::ok);
    first = real;
    CHECK(rig.display.in_flight() == 1);
    rig.panel.release(0, Status::ok);
    CHECK(rig.display.in_flight() == 0);
    rig.panel.release(0, Status::io_error);
    CHECK(rig.display.feedback().dropped == 0);
    // The replay left noise in the first strip, so only the bookkeeping matters from here.
    rig.panel.busy = 0;
    rig.display.poll();
    rig.drain();
    CHECK(rig.display.feedback().presented == 1);
}

TEST_CASE("generations continue after the boot display on the same port") {
    SteppedClock clock;
    StripPool pool{};
    Panel panel(reference_size, pool);
    BootDisplay boot{panel, clock, reference_size, eyes_pool, pool};
    REQUIRE(boot.show(Face::booting, {7}, {{1000}}) == Status::ok);
    for (int i = 0; i < 100 && !boot.drained(); ++i) {
        boot.poll();
    }
    REQUIRE(boot.drained());
    auto config = Rig::config(reference_size, 25);
    config.after = boot.feedback().last_presented;
    EyesDisplay eyes{panel, clock, pool, config};
    REQUIRE(eyes.show({Activity::listening}) == Status::ok);
    eyes.poll();
    CHECK(panel.submitted.back().operation == hal::Operation{{8}, 1});
    for (int i = 0; i < 100 && !eyes.drained(); ++i) {
        eyes.poll();
    }
    REQUIRE(eyes.drained());
    CHECK(eyes.last_generation().value == 8);
    Eyes twin(reference_size, 25);
    twin.update({Activity::listening}, {0});
    CHECK(panel.pixels == picture(twin.scene({0}), reference_size));
}

TEST_CASE("an unsupported configuration is refused and never draws") {
    auto broken = std::array{Rig::config(reference_size, 1), Rig::config(reference_size, 1),
                             Rig::config({95, 80}, 1), Rig::config({3000, 240}, 1)};
    broken[0].frame_us = 0;
    broken[1].strip_us = 0;
    for (const auto &config : broken) {
        SteppedClock clock;
        StripPool pool{};
        Panel panel(reference_size, pool);
        EyesDisplay display{panel, clock, pool, config};
        CHECK(display.show({Activity::error}) == Status::invalid);
        display.poll();
        display.pause();
        display.resume();
        display.poll();
        CHECK(panel.submitted.empty());
        CHECK(display.drained());
    }
}
