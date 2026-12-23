#include <doctest.h>

#include "FW-005/spy.hpp"
#include "mikrobi/ports/board_clock.hpp"
#include "mikrobi/ports/robot.hpp"

using namespace mikrobi;
using namespace mikrobi::test;

TEST_CASE("the front shows what the session wants and counts the presses") {
    Spy spy;
    std::array<std::uint8_t, 4096> wire{};
    ui::StripPool pool{};
    board::Panel panel{spy, t25s_shape, tuning, {wire.data(), wire.size()}};
    board::BringUp board{spy, panel};
    const board::Painter painter{
        nullptr, [](void *, std::uint16_t *, std::uint16_t, std::uint16_t) noexcept {}};
    REQUIRE(board.start(painter, {pool[0].data(), pool[0].size()}).ok());
    const ports::BoardClock clock{spy};
    ports::Shared shared;
    ports::FrontPart front{board, panel, clock, pool, 1, shared};
    const auto run = [&](int ms) {
        for (int i = 0; i < ms; i += 2) {
            spy.time += 2000;
            front.poll();
        }
    };
    run(400);
    const auto asleep = spy.memory;
    shared.expression = app::Expression::listening;
    const auto transfers = spy.transfers.size();
    run(50);
    CHECK(spy.memory != asleep);
    CHECK(spy.transfers.size() - transfers <= 24);
    CHECK_FALSE(spy.overflowed);

    spy.down = true;
    run(60);
    CHECK(shared.presses == 1);
    spy.down = false;
    run(60);
    spy.down = true;
    run(60);
    CHECK(shared.presses == 2);

    for (int i = 0; i < 100 && !front.close(); ++i) {
        spy.time += 2000;
    }
    const auto sent = spy.transfers.size();
    CHECK(front.close());
    CHECK(spy.transfers.size() == sent);
}
