#include <doctest.h>

#include <vector>

#include "FW-005/spy.hpp"
#include "mikrobi/ports/board_clock.hpp"
#include "mikrobi/ports/button_port.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::test;
using hal::ButtonEdge;

struct Finger {
    Spy spy;
    std::array<std::uint8_t, 4096> wire{};
    std::array<std::uint16_t, 2048> canvas{};
    board::Panel panel{spy, t25s_shape, tuning, {wire.data(), wire.size()}};
    board::BringUp board{spy, panel};
    ports::BoardClock clock{spy};
    ports::ButtonPort port{board, clock};
    std::vector<hal::ButtonEvent> events;
    std::uint64_t sequence = 0;

    explicit Finger(bool down = false) {
        spy.down = down;
        const board::Painter painter{
            nullptr, [](void *, std::uint16_t *, std::uint16_t, std::uint16_t) noexcept {}};
        REQUIRE(board.start(painter, {canvas.data(), canvas.size()}).ok());
    }
    Status next(std::uint64_t generation = 1, std::uint64_t limit_us = 10'000'000) {
        return port.next({{{generation}, ++sequence}, {{spy.time + limit_us}}},
                         {this, [](void *self, const hal::ButtonEvent &event) noexcept {
                              static_cast<Finger *>(self)->events.push_back(event);
                          }});
    }
    void hold(bool down) {
        spy.down = down;
        for (int i = 0; i < 6; ++i) {
            spy.time += 10'000;
            port.poll();
        }
    }
};
} // namespace

TEST_CASE("each read takes one edge, and quick edges wait for the next read") {
    Finger finger;
    finger.hold(true);
    finger.hold(false); // Nobody has asked yet.
    REQUIRE(finger.next() == Status::ok);
    CHECK(finger.next() == Status::busy);
    finger.hold(false);
    CHECK(finger.events.empty());
    const auto pressed = finger.spy.time + 10'000;
    finger.hold(true);
    REQUIRE(finger.events.size() == 1);
    CHECK(finger.events[0].result.status == Status::ok);
    CHECK(finger.events[0].edge == ButtonEdge::pressed);
    CHECK(finger.events[0].observed_at.us == pressed);
    finger.hold(false);
    CHECK(finger.events.size() == 1);
    REQUIRE(finger.next() == Status::ok);
    finger.port.poll();
    REQUIRE(finger.events.size() == 2);
    CHECK(finger.events[1].edge == ButtonEdge::released);
}

TEST_CASE("a button that was held at the boot is no press") {
    Finger finger{true};
    REQUIRE(finger.next() == Status::ok);
    finger.hold(true);
    CHECK(finger.events.empty());
    finger.hold(false);
    REQUIRE(finger.events.size() == 1);
    CHECK(finger.events[0].edge == ButtonEdge::released);
}

TEST_CASE("reads end once by cancel, deadline or overrun") {
    Finger finger;
    REQUIRE(finger.next(1) == Status::ok);
    finger.port.cancel({1});
    finger.port.cancel({1});
    CHECK(finger.events.empty());
    CHECK(finger.next(1) == Status::stale);
    finger.port.poll();
    finger.port.poll();
    REQUIRE(finger.events.size() == 1);
    CHECK(finger.events[0].result.status == Status::cancelled);

    CHECK(finger.next(2, 0) == Status::timed_out);
    REQUIRE(finger.next(2, 20'000) == Status::ok);
    finger.hold(false);
    REQUIRE(finger.events.size() == 2);
    CHECK(finger.events[1].result.status == Status::timed_out);

    for (int i = 0; i < 6; ++i) {
        finger.hold(i % 2 == 0);
    }
    REQUIRE(finger.next(2) == Status::ok);
    finger.port.poll();
    REQUIRE(finger.events.size() == 3);
    CHECK(finger.events[2].result.status == Status::io_error);
    REQUIRE(finger.next(2) == Status::ok);
    finger.hold(true);
    CHECK(finger.events.size() == 4);
    CHECK(finger.next(0) == Status::invalid);
}
