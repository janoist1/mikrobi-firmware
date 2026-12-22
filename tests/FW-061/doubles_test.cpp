#include <doctest.h>

#include <atomic>
#include <cstring>

#include "clocks.hpp"
#include "desktop.hpp"
#include "doubles/scripted_buttons.hpp"
#include "doubles/scripted_camera.hpp"
#include "doubles/scripted_power.hpp"
#include "doubles/scripted_wake.hpp"
#include "support.hpp"

using mikrobi::hal::Button;
using mikrobi::hal::ButtonEdge;
using mikrobi::hal::Status;
using mikrobi::hal::WakeDetector;
using mikrobi::host::ScriptedCamera;
using namespace mikrobi::test;

TEST_CASE("scripted button edges arrive in order with their own timestamps") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::ScriptedButtons buttons(clock);
    Events<mikrobi::hal::ButtonEvent> events;
    buttons.schedule(Button::volume_up, ButtonEdge::pressed, {5}); // Before anyone listens.
    buttons.schedule(Button::primary, ButtonEdge::pressed, {20});
    buttons.schedule(Button::primary, ButtonEdge::released, {30});
    clock.advance(10);
    REQUIRE(buttons.next(request(1, 1), events.receiver()) == Status::ok);
    CHECK(buttons.next(request(1, 2), events.receiver()) == Status::busy);
    buttons.poll();
    CHECK(events.count() == 0);
    clock.advance(30);
    buttons.poll();
    REQUIRE(buttons.next(request(1, 2), events.receiver()) == Status::ok);
    buttons.poll();
    REQUIRE(events.count() == 2);
    CHECK(events.all[0].observed_at.us == 20);
    CHECK(events.all[0].edge == ButtonEdge::pressed);
    CHECK(events.all[1].observed_at.us == 30);
    CHECK(events.all[1].edge == ButtonEdge::released);
    CHECK(events.all[1].button == Button::primary);
}

TEST_CASE("button cancel drops buffered edges and an overrun is an input failure") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::ScriptedButtons buttons(clock);
    Events<mikrobi::hal::ButtonEvent> events;
    REQUIRE(buttons.next(request(1, 1), events.receiver()) == Status::ok);
    buttons.schedule(Button::primary, ButtonEdge::pressed, {1});
    clock.advance(1);
    buttons.cancel({1});
    buttons.poll();
    REQUIRE(events.count() == 1);
    CHECK(events.status(0) == Status::cancelled);
    REQUIRE(buttons.next(request(2, 1), events.receiver()) == Status::ok);
    buttons.poll();
    CHECK(events.count() == 1); // The edge from before the cancel is gone.

    for (std::uint64_t at = 2; at < 2 + mikrobi::host::ScriptedButtons::edge_capacity + 1; ++at) {
        buttons.schedule(Button::volume_down, ButtonEdge::pressed, {at});
    }
    clock.advance(20);
    buttons.poll();
    REQUIRE(events.count() == 2);
    CHECK(events.status(1) == Status::io_error);
    REQUIRE(buttons.next(request(2, 2, 22), events.receiver()) == Status::ok);
    clock.advance(1);
    buttons.poll();
    REQUIRE(events.count() == 3);
    CHECK(events.status(2) == Status::timed_out);
}

// The same story for both button adapters. Each returns the edges that generation 2 sees.
TEST_CASE("a new generation drops unread edges as the desktop keyboard does") {
    using mikrobi::desktop::Key;
    TickingClock clock;
    clock.advance(10);
    const std::atomic<bool> closing{false};
    mikrobi::desktop::Keyboard keyboard(clock, closing);
    mikrobi::host::ScriptedButtons scripted(clock);
    const auto press = [&](bool down) {
        clock.advance(1);
        keyboard.key(Key::space, down);
        scripted.schedule(Button::primary, down ? ButtonEdge::pressed : ButtonEdge::released,
                          clock.now());
    };
    Events<mikrobi::hal::ButtonEvent> seen[2];
    const auto arm = [&](std::uint64_t generation, std::uint64_t sequence) {
        REQUIRE(keyboard.next(request(generation, sequence), seen[0].receiver()) == Status::ok);
        REQUIRE(scripted.next(request(generation, sequence), seen[1].receiver()) == Status::ok);
    };
    const auto poll = [&] {
        keyboard.poll();
        scripted.poll();
        CHECK(seen[0].count() == seen[1].count());
    };
    arm(1, 1);
    press(true);
    poll();
    REQUIRE(seen[1].count() == 1);
    press(false); // Unread when the next generation starts.
    clock.advance(1);
    arm(2, 1);
    poll();
    CHECK(seen[1].count() == 1);
    press(true);
    poll();
    REQUIRE(seen[1].count() == 2);
    for (const auto &events : seen) {
        CHECK(events.status(1) == Status::ok);
        CHECK(events.all[1].edge == ButtonEdge::pressed);
        CHECK(events.all[1].observed_at.us == clock.now().us);
    }
}

TEST_CASE("an overrun ends with its generation and edges sort by time") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::ScriptedButtons buttons(clock);
    Events<mikrobi::hal::ButtonEvent> events;
    buttons.schedule(Button::primary, ButtonEdge::released, {31});
    buttons.schedule(Button::primary, ButtonEdge::pressed, {30});
    REQUIRE(buttons.next(request(1, 1, 5), events.receiver()) == Status::ok);
    clock.advance(5);
    buttons.poll(); // Timed out, so nothing is waiting but generation 1 still listens.
    for (std::uint64_t at = 6; at < 16; ++at) {
        buttons.schedule(Button::volume_up, ButtonEdge::pressed, {at});
    }
    clock.advance(15);
    REQUIRE(buttons.next(request(2, 1), events.receiver()) == Status::ok);
    clock.advance(20);
    buttons.poll();
    REQUIRE(events.count() == 2);
    CHECK(events.status(1) == Status::ok);
    CHECK(events.all[1].observed_at.us == 30);
    REQUIRE(buttons.next(request(2, 2), events.receiver()) == Status::ok);
    buttons.poll();
    CHECK(events.all.at(2).edge == ButtonEdge::released);
}

TEST_CASE("scripted power reports the supply and applies only successful transitions") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::ScriptedPower power(clock);
    Events<mikrobi::hal::PowerState> states;
    Events<mikrobi::hal::Completion> transitions;
    power.supply = {3'450, true, true};
    power.script.push({Status::ok, 7});
    power.script.push({Status::io_error, 0});
    clock.advance(1);
    REQUIRE(power.measure(request(1, 1), states.receiver()) == Status::ok);
    REQUIRE(power.set_mode(request(1, 2), mikrobi::hal::PowerMode::sleep, transitions.receiver()) ==
            Status::ok);
    power.poll();
    CHECK(states.count() == 0); // Delayed.
    REQUIRE(transitions.count() == 1);
    CHECK(transitions.status(0) == Status::io_error);
    CHECK(power.mode() == mikrobi::hal::PowerMode::active);
    clock.advance(7);
    REQUIRE(power.set_mode(request(1, 3), mikrobi::hal::PowerMode::sleep, transitions.receiver()) ==
            Status::ok);
    power.poll();
    REQUIRE(states.count() == 1);
    CHECK(states.all[0].observed_at.us == 8);
    CHECK(states.all[0].battery_mv == 3'450);
    CHECK(states.all[0].charging);
    CHECK(power.mode() == mikrobi::hal::PowerMode::sleep);
}

TEST_CASE("scripted wake hits the block that contains the position") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool(1, 2, 320);
    mikrobi::host::ScriptedWake wake(pool, clock);
    Events<mikrobi::hal::WakeResult> events;
    wake.hit_at({160}, WakeDetector::model_b);
    const auto infer = [&](std::uint64_t generation, std::uint64_t sequence, std::uint64_t first) {
        return wake.infer(request(generation, sequence), pool.buffer(0), {first}, {16'000},
                          events.receiver());
    };
    CHECK(wake.infer(request(1, 1), pool.buffer(0), {0}, {8'000}, events.receiver()) ==
          Status::unsupported);
    REQUIRE(infer(1, 1, 0) == Status::ok);
    wake.poll();
    CHECK(infer(1, 2, 161) == Status::invalid); // A gap in the sample clock.
    REQUIRE(infer(1, 2, 160) == Status::ok);
    wake.poll();
    REQUIRE(events.count() == 2);
    CHECK(events.all[0].detector == WakeDetector::none);
    CHECK(events.all[0].through.value == 160);
    CHECK(events.all[1].detector == WakeDetector::model_b);
    CHECK(events.all[1].through.value == 320);

    wake.script.push({Status::io_error, 0});
    REQUIRE(infer(1, 3, 320) == Status::ok);
    wake.poll();
    CHECK(events.status(2) == Status::io_error);
    CHECK(events.all[2].transfer.bytes == 0);
    REQUIRE(infer(1, 4, 160) == Status::ok); // The failure dropped the history.
    wake.cancel({1});
    REQUIRE(infer(2, 1, 0) == Status::invalid); // The cancelled block still holds the slot.
    wake.poll();
    CHECK(events.status(3) == Status::cancelled);
    CHECK(events.all[3].detector == WakeDetector::none);
    REQUIRE(infer(2, 1, 0) == Status::ok);
    wake.poll();
    CHECK(events.count() == 5);
}

TEST_CASE("wake history follows the outcomes of queued blocks in order") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool(1, 3, 320);
    mikrobi::host::ScriptedWake wake(pool, clock);
    Events<mikrobi::hal::WakeResult> events;
    std::uint64_t sequence = 0;
    const auto infer = [&](std::uint16_t index, std::uint64_t first) {
        return wake.infer(request(1, ++sequence), pool.buffer(index), {first}, {16'000},
                          events.receiver());
    };
    wake.script.push({Status::io_error, 0});
    REQUIRE(infer(0, 0) == Status::ok);
    REQUIRE(infer(1, 160) == Status::ok);
    CHECK(infer(2, 800) == Status::invalid); // Queued blocks are consecutive.
    wake.poll();
    REQUIRE(events.count() == 2);
    REQUIRE(events.status(0) == Status::io_error);
    REQUIRE(events.status(1) == Status::ok);
    CHECK(infer(0, 800) == Status::invalid); // The second block started a history.
    wake.script.push({Status::ok, 0});
    wake.script.push({Status::io_error, 0});
    REQUIRE(infer(0, 320) == Status::ok);
    REQUIRE(infer(1, 480) == Status::ok);
    wake.poll();
    REQUIRE(events.status(3) == Status::io_error);
    CHECK(infer(0, 8'000) == Status::ok); // The last block failed, so any position will do.
    wake.poll();
}

TEST_CASE("camera frames that cannot fit are refused before rendering") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool(1, 1, 65'534);
    Events<mikrobi::hal::CameraFrame> events;
    const auto capture = [&](mikrobi::host::CameraGeometry geometry) {
        ScriptedCamera camera(pool, clock, geometry, 1);
        const auto status = camera.capture(request(1, 1), pool.buffer(0), events.receiver());
        camera.poll();
        return status;
    };
    // 65538 * 65535 bytes is 65534 in 32 bits, exactly the size of the slot.
    CHECK(capture({32'769, 65'535}) == Status::no_space);
    CHECK(capture({0, 24}) == Status::unsupported);
    CHECK(capture({32, 0}) == Status::unsupported);
    CHECK(events.count() == 0);
    CHECK_FALSE(pool.loaned(pool.buffer(0).handle));
}

TEST_CASE("a scripted device observes its result after the work") {
    TickingClock clock;
    mikrobi::host::BufferPool pool(1, 1, 32 * 24 * 2);
    ScriptedCamera camera(pool, clock, {}, 1);
    Events<mikrobi::hal::CameraFrame> events;
    // Submission reads 0, poll finds the work at 1 and captures at 2, the completion is late at 3.
    clock.tick(1);
    REQUIRE(camera.capture(request(1, 1, 3), pool.buffer(0), events.receiver()) == Status::ok);
    camera.poll();
    REQUIRE(events.count() == 1);
    CHECK(events.status(0) == Status::timed_out);
    CHECK(events.all[0].width == 0);
    // The late frame was never delivered, so it does not count.
    clock.tick(0);
    REQUIRE(camera.capture(request(1, 2), pool.buffer(0), events.receiver()) == Status::ok);
    camera.poll();
    REQUIRE(events.status(1) == Status::ok);
    std::uint16_t pixel = 0;
    std::memcpy(&pixel, pool.core_data(pool.buffer(0).handle), sizeof(pixel));
    CHECK(pixel == ScriptedCamera::pixel(1, 0, 0, 0));
}

TEST_CASE("a late power transition or button read changes nothing") {
    TickingClock clock;
    mikrobi::host::ScriptedPower power(clock);
    mikrobi::host::ScriptedButtons buttons(clock);
    Events<mikrobi::hal::Completion> transitions;
    Events<mikrobi::hal::ButtonEvent> edges;
    const auto before = power.mode();
    REQUIRE(before != mikrobi::hal::PowerMode::sleep);
    clock.tick(1);
    // Submission reads 0, poll expires the measurements at 1 and the transitions at 2.
    REQUIRE(power.set_mode(request(1, 1, 3), mikrobi::hal::PowerMode::sleep,
                           transitions.receiver()) == Status::ok);
    power.poll();
    REQUIRE(transitions.status(0) == Status::timed_out);
    CHECK(power.mode() == before);

    clock.tick(0);
    REQUIRE(buttons.next(request(1, 1), edges.receiver()) == Status::ok);
    buttons.schedule(Button::primary, ButtonEdge::pressed, clock.now());
    buttons.poll();
    buttons.schedule(Button::primary, ButtonEdge::released, clock.now());
    const auto start = clock.now().us;
    clock.tick(1);
    REQUIRE(buttons.next(request(1, 2, start + 2), edges.receiver()) == Status::ok);
    buttons.poll(); // Takes the edge at start + 1 and is late at start + 2.
    REQUIRE(edges.status(1) == Status::timed_out);
    clock.tick(0);
    REQUIRE(buttons.next(request(1, 3), edges.receiver()) == Status::ok);
    buttons.poll();
    REQUIRE(edges.count() == 3);
    CHECK(edges.all[2].edge == ButtonEdge::released);
}

TEST_CASE("the failure of the latest wake block outlives earlier blocks") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool(1, 3, 320);
    mikrobi::host::ScriptedWake wake(pool, clock);
    Events<mikrobi::hal::WakeResult> events;
    const auto infer = [&](std::uint16_t index, std::uint64_t sequence, std::uint64_t first,
                           std::uint64_t due_us = kLate) {
        return wake.infer(request(1, sequence, due_us), pool.buffer(index), {first}, {16'000},
                          events.receiver());
    };
    wake.script.push({Status::ok, 100});
    REQUIRE(infer(0, 1, 0) == Status::ok);
    REQUIRE(infer(1, 2, 160, 50) == Status::ok);
    clock.advance(50);
    wake.poll(); // Only the second block returns.
    REQUIRE(events.count() == 1);
    REQUIRE(events.status(0) == Status::timed_out);
    SUBCASE("while an earlier block is pending") {}
    SUBCASE("after an earlier block succeeded") {
        clock.advance(50);
        wake.poll();
        REQUIRE(events.status(1) == Status::ok);
    }
    CHECK(infer(2, 3, 8'000) == Status::ok);
    clock.advance(50);
    wake.poll();
    CHECK(infer(2, 4, 0) == Status::invalid); // The new history counts.
}

TEST_CASE("camera leases can be denied, are exclusive and always return") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool(1, 2, 32 * 24 * 2);
    ScriptedCamera camera(pool, clock, {32, 24}, 9);
    Events<mikrobi::hal::CameraFrame> events;
    const auto capture = [&](std::uint64_t sequence, std::uint16_t slot,
                             std::uint64_t due = kLate) {
        return camera.capture(request(1, sequence, due), pool.buffer(slot), events.receiver());
    };
    camera.deny_leases(2);
    CHECK(capture(1, 0) == Status::busy);
    CHECK(capture(1, 0) == Status::busy);
    CHECK_FALSE(pool.loaned(pool.buffer(0).handle));
    CHECK(camera.capture(request(1, 1), slot(pool, 0, 100), events.receiver()) == Status::no_space);

    camera.script.push({Status::ok, 50});
    REQUIRE(capture(1, 0, 40) == Status::ok);
    CHECK(capture(2, 1) == Status::busy); // One lease.
    clock.advance(50);
    camera.poll();
    REQUIRE(events.count() == 1);
    CHECK(events.status(0) == Status::timed_out);
    CHECK(events.all[0].transfer.bytes == 0);
    CHECK(events.all[0].width == 0);
    CHECK_FALSE(pool.loaned(pool.buffer(0).handle));

    REQUIRE(capture(2, 0) == Status::ok);
    camera.poll();
    REQUIRE(events.count() == 2);
    CHECK(events.status(1) == Status::ok);
    CHECK(events.all[1].stride_bytes == 64);
    CHECK(events.all[1].transfer.bytes == 32 * 24 * 2);
    std::uint16_t last = 0;
    std::memcpy(&last, pool.core_data(pool.buffer(0).handle) + 23 * 64 + 31 * 2, sizeof(last));
    CHECK(last == ScriptedCamera::pixel(9, 0, 31, 23));
    CHECK(last != ScriptedCamera::pixel(9, 1, 31, 23));
    CHECK(last != ScriptedCamera::pixel(10, 0, 31, 23));
}

TEST_CASE("a seeded device script replays the same outcomes and delays") {
    struct Seen {
        Status status;
        std::uint64_t at;
        bool operator==(const Seen &other) const {
            return status == other.status && at == other.at;
        }
    };
    const auto run = [](std::uint32_t seed) {
        mikrobi::host::SteppedClock clock;
        mikrobi::host::BufferPool pool(1, 1, 32 * 24 * 2);
        ScriptedCamera camera(pool, clock, {}, seed);
        camera.script.push_seeded(seed, 40, 30, {Status::ok, Status::ok, Status::io_error});
        Events<mikrobi::hal::CameraFrame> events;
        std::vector<Seen> seen;
        for (std::uint64_t sequence = 1; sequence <= 40; ++sequence) {
            REQUIRE(camera.capture(request(1, sequence, clock.now().us + 25), pool.buffer(0),
                                   events.receiver()) == Status::ok);
            while (events.count() < sequence) {
                camera.poll();
                clock.advance(1);
            }
            seen.push_back({events.status(sequence - 1), clock.now().us});
        }
        return seen;
    };
    const auto first = run(5);
    CHECK(first == run(5));
    CHECK_FALSE(first == run(6));
    for (const auto expected : {Status::ok, Status::io_error, Status::timed_out}) {
        CHECK(std::any_of(first.begin(), first.end(),
                          [expected](const Seen &seen) { return seen.status == expected; }));
    }
}
