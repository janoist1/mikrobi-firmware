#include <doctest.h>

#include "panel.hpp"

#include <numeric>

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::ui;
using hal::Status;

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

    // The poll at 200 ms served the tick at 180 ms. The poll at one second serves 980 ms.
    rig.at(1'000'000);
    rig.display.poll();
    rig.drain();
    CHECK(rig.display.feedback().presented == 1);
    CHECK(rig.display.feedback().redraw_age_us == 1'000'000);
    CHECK(rig.panel.pixels == rig.expected(980'000));
}

TEST_CASE("the frame of a new activity is retried once at the next poll") {
    enum class Fault { refusal, io, timeout };
    for (const auto fault : {Fault::refusal, Fault::io, Fault::timeout}) {
        CAPTURE(static_cast<int>(fault));
        for (const unsigned failures : {1U, 2U}) {
            HeldRig rig;
            rig.show({Activity::sleeping});
            rig.display.poll();
            rig.drain();
            rig.at(200'000);
            rig.display.poll();
            rig.drain();
            const auto presented = rig.display.feedback().presented;
            const auto generation = rig.display.last_generation().value;
            std::uint64_t now = 201'000;
            rig.at(now);
            rig.show({Activity::attention});
            // The grid restarts at each attempt. A failure costs one poll, not a tick.
            for (unsigned i = 0; i < failures; ++i) {
                rig.panel.refuse = fault == Fault::refusal ? Status::busy : Status::ok;
                rig.display.poll();
                CHECK(rig.display.last_generation().value == generation + 1 + i);
                if (fault != Fault::refusal) {
                    rig.release(fault == Fault::io ? Status::io_error : Status::timed_out);
                }
                CHECK(rig.display.drained());
                CHECK(rig.display.feedback().dropped == i + 1);
                now += 1000;
                rig.at(now);
            }
            rig.panel.refuse = Status::ok;
            rig.display.poll();
            if (failures == 2) { // The second failure waits for the tick of the retry.
                CHECK(rig.display.drained());
                rig.at(281'999);
                rig.display.poll();
                CHECK(rig.display.drained());
                CHECK(rig.display.last_generation().value == generation + 2);
                now = 282'000;
                rig.at(now);
                rig.display.poll();
            }
            CHECK(rig.panel.busy == 1);
            rig.drain();
            CHECK(rig.display.feedback().presented == presented + 1);
            CHECK(rig.display.feedback().activity_age_us == now - 201'000);
            CHECK(rig.panel.pixels == rig.expected(now));
        }
    }
}

TEST_CASE("a failed older frame leaves the retry of the newer activity untouched") {
    HeldRig rig;
    rig.show({Activity::attention});
    rig.display.poll();
    rig.at(1000);
    rig.show({Activity::listening});
    rig.release(Status::io_error);
    rig.display.poll(); // The first attempt for listening.
    CHECK(rig.display.last_generation().value == 2);
    rig.release(Status::io_error);
    rig.at(2000);
    rig.display.poll(); // Its one retry.
    CHECK(rig.display.last_generation().value == 3);
    rig.release(Status::io_error);
    rig.at(3000);
    rig.display.poll();
    CHECK(rig.display.last_generation().value == 3);
    CHECK(rig.display.drained());
    rig.show({Activity::thinking}); // The next activity has a retry of its own.
    rig.display.poll();
    rig.release(Status::io_error);
    rig.at(4000);
    rig.display.poll();
    CHECK(rig.display.last_generation().value == 5);
    rig.drain();
    CHECK(rig.panel.pixels == rig.expected(4000));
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

TEST_CASE("pause fences the frame and resume repaints the whole screen") {
    HeldRig rig;
    rig.show({Activity::speaking});
    rig.display.poll();
    rig.drain();
    rig.at(80'000);
    rig.speak();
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
    // The same activity between two ticks: only resume itself asks for the repaint.
    rig.at(3'010'000);
    rig.display.pause();
    rig.at(9'010'000);
    rig.display.resume();
    rig.display.poll();
    CHECK(rig.panel.busy == 1);
    rig.drain();
    CHECK(rig.panel.pixels == rig.expected(9'010'000));
    // A change that was never shown does not age during a pause.
    rig.at(9'020'000);
    rig.show({Activity::sleeping});
    rig.display.pause();
    rig.at(3'600'000'000);
    rig.display.resume();
    rig.display.poll();
    rig.at(3'600'004'000);
    rig.drain();
    CHECK(rig.display.feedback().activity_age_us == 4'000);
    CHECK(rig.display.feedback().max_activity_age_us == 4'000);
    CHECK(rig.display.feedback().skipped == 0);
    const auto sent = rig.panel.submitted.size();
    rig.display.resume(); // Without a pause this is no reason to repaint.
    rig.display.poll();
    CHECK(rig.panel.submitted.size() == sent);
}

TEST_CASE("a pause leaves the early retry of the new activity untouched") {
    HeldRig rig;
    rig.display.poll();
    rig.drain();
    rig.at(10'000);
    rig.show({Activity::attention});
    rig.display.poll();
    REQUIRE(rig.panel.busy == 1);
    rig.display.pause();
    rig.release(Status::cancelled);
    rig.at(500'000);
    rig.display.resume();
    rig.panel.refuse = Status::busy;
    rig.display.poll();
    CHECK(rig.display.feedback().refused == 1);
    rig.panel.refuse = Status::ok;
    rig.at(501'000);
    rig.display.poll();
    CHECK(rig.panel.busy == 1); // The retry, not the tick at 580 ms.
    rig.drain();
    CHECK(rig.display.feedback().activity_age_us == 1'000);
    CHECK(rig.panel.pixels == rig.expected(501'000));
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
