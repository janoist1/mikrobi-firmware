#include <doctest.h>

#include <vector>

#include "FW-005/spy.hpp"
#include "mikrobi/ports/board_clock.hpp"
#include "mikrobi/ports/panel_display.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::test;

struct Screen {
    Spy spy;
    std::array<std::uint8_t, 4096> wire{};
    board::Panel panel{spy, t25s_shape, tuning, {wire.data(), wire.size()}};
    ports::BoardClock clock{spy};
    ui::StripPool pool{};
    ports::PanelDisplay display{panel, clock, pool};
    std::vector<hal::BufferCompletion> events;

    explicit Screen(bool ready = true) {
        if (ready) {
            REQUIRE(panel.init() == Status::ok);
        }
    }
    Status present(std::uint64_t generation, std::uint64_t sequence, std::uint16_t slot,
                   std::uint64_t limit_us = 100'000, std::uint16_t y = 0) {
        pool[slot].fill(static_cast<std::uint16_t>(0x100 * (slot + 1)));
        return display.present({{{generation}, sequence}, {{spy.time + limit_us}}},
                               {{{1, slot}, 2 * 100 * 8}, 0, y, 100, 8, 200},
                               {this, [](void *self, const hal::BufferCompletion &event) noexcept {
                                    static_cast<Screen *>(self)->events.push_back(event);
                                }});
    }
    void run(int polls = 1) {
        for (int i = 0; i < polls; ++i) {
            spy.time += 1000;
            display.poll();
        }
    }
};
} // namespace

TEST_CASE("strips reach the panel in order and come back once") {
    Screen screen;
    REQUIRE(screen.present(1, 1, 0) == Status::ok);
    REQUIRE(screen.present(1, 2, 1, 100'000, 8) == Status::ok);
    CHECK(screen.present(1, 3, 0) == Status::invalid); // Still lent.
    CHECK(screen.spy.transfers.size() == 1);           // One at a time.
    screen.run(4);
    REQUIRE(screen.events.size() == 2);
    for (std::uint16_t i = 0; i < 2; ++i) {
        CHECK(screen.events[i].result.status == Status::ok);
        CHECK(screen.events[i].buffer.slot == i);
        CHECK(screen.events[i].bytes == 1600);
    }
    CHECK(screen.spy.transfers.size() == 2);
    CHECK(screen.spy.written() == 1600);
    CHECK_FALSE(screen.spy.overflowed);
    CHECK(screen.present(1, 3, 0) == Status::ok);
    screen.run(2);
    CHECK(screen.events.size() == 3);
}

TEST_CASE("cancel ends all strips, and the panel finishes in the background") {
    Screen screen;
    screen.spy.transfer_us = 5000;
    REQUIRE(screen.present(1, 1, 0) == Status::ok);
    REQUIRE(screen.present(1, 2, 1) == Status::ok);
    screen.display.cancel({1});
    screen.display.cancel({1});
    CHECK(screen.events.empty());
    CHECK(screen.present(1, 3, 0) == Status::stale);
    screen.run();
    REQUIRE(screen.events.size() == 2);
    CHECK(screen.events[0].result.status == Status::cancelled);
    CHECK(screen.events[1].result.status == Status::cancelled);
    CHECK(screen.events[1].bytes == 0);
    // The new strip waits for the old transfer and does not disturb it.
    REQUIRE(screen.present(2, 1, 0) == Status::ok);
    CHECK(screen.spy.transfers.size() == 1);
    screen.run(12);
    REQUIRE(screen.events.size() == 3);
    CHECK(screen.events[2].result.status == Status::ok);
}

TEST_CASE("a strip that is due ends late, and a stuck panel blocks nobody") {
    Screen screen;
    screen.spy.stuck = true;
    REQUIRE(screen.present(1, 1, 0, 3000) == Status::ok);
    REQUIRE(screen.present(1, 2, 1, 5000) == Status::ok);
    CHECK(screen.present(1, 3, 1, 0) == Status::invalid);
    screen.run(2);
    CHECK(screen.events.empty());
    screen.run(1); // Due at equality.
    REQUIRE(screen.events.size() == 1);
    CHECK(screen.events[0].result.status == Status::timed_out);
    screen.run(5);
    REQUIRE(screen.events.size() == 2);
    CHECK(screen.events[1].result.status == Status::timed_out);
    CHECK(screen.present(1, 3, 0, 0) == Status::timed_out);
}

TEST_CASE("panel errors and bad strips") {
    Screen screen;
    screen.spy.fail_at = static_cast<int>(screen.spy.log.size());
    REQUIRE(screen.present(1, 1, 0) == Status::ok);
    screen.run();
    REQUIRE(screen.events.size() == 1);
    CHECK(screen.events[0].result.status == Status::io_error);
    CHECK(screen.events[0].bytes == 0);

    const auto refused = [&screen](hal::DisplayStrip strip) {
        return screen.display.present({{{2}, 1}, {{UINT64_MAX}}}, strip,
                                      {&screen, [](void *, const auto &) noexcept {}});
    };
    CHECK(refused({{{1, 0}, 1600}, 0, 0, 0, 8, 200}) == Status::invalid);
    CHECK(refused({{{1, 0}, 1600}, 200, 0, 100, 8, 200}) == Status::invalid);
    CHECK(refused({{{1, 0}, 1600}, 0, 233, 100, 8, 200}) == Status::invalid);
    CHECK(refused({{{1, 0}, 8000}, 0, 0, 100, 8, 200}) == Status::invalid);
    CHECK(refused({{{1, 2}, 1600}, 0, 0, 100, 8, 200}) == Status::invalid);
    CHECK(refused({{{2, 0}, 1600}, 0, 0, 100, 8, 200}) == Status::invalid);

    Screen dark{false}; // The panel was never set up.
    REQUIRE(dark.present(1, 1, 0) == Status::ok);
    dark.run();
    REQUIRE(dark.events.size() == 1);
    CHECK(dark.events[0].result.status == Status::unavailable);
}
