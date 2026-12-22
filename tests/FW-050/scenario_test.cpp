#include "FW-058/fakes/audio.hpp"
#include "scenario.hpp"
#include <doctest.h>
#include <type_traits>

using namespace harness;
using mikrobi::hal::Status;

TEST_CASE("capture unwraps counters and reports missing blocks per boot") {
    const auto result = run_script(
        1, {{Op::block, 0xfffffff8}, {Op::block, 0}, {Op::block, 16}, {Op::reset}, {Op::block, 8}});
    CHECK(result.completions == std::vector<Status>(4, Status::ok));
    CHECK(result.positions == std::vector<std::uint64_t>{0, 8, 24, 0});
    CHECK(result.wraps == 1);
    CHECK(result.missed == 1);
    CHECK(result.resets == 1);
    CHECK(result.now_us == 500);
}

TEST_CASE("radio deadline wins at equality and late writes have no effect") {
    const auto result =
        run_script(2, {{Op::advance, 42}, {Op::write, 99}, {Op::write, 100}, {Op::write, 110}});
    CHECK(result.completions ==
          std::vector<Status>{Status::ok, Status::timed_out, Status::timed_out});
    CHECK(result.peer_values == std::vector<unsigned>{1, 1, 1});
    CHECK(result.now_us == 351);
}

TEST_CASE("peer loss distinguishes request and response loss") {
    for (unsigned seed : {0U, 3U}) {
        const auto result = run_script(seed, {{Op::peer_loss}});
        CHECK(result.completions == std::vector<Status>{Status::disconnected});
        CHECK(result.peer_values == std::vector<unsigned>{seed == 0 ? 1U : 0U});
    }
}

TEST_CASE("power interruption persists only a torn prefix across reset") {
    const auto result = run_script(3, {{Op::program},
                                       {Op::reset},
                                       {Op::inspect},
                                       {Op::interrupt},
                                       {Op::inspect},
                                       {Op::reset},
                                       {Op::inspect}});
    CHECK(result.resets == 3);
    CHECK(result.completions ==
          std::vector<Status>{Status::ok, Status::ok, Status::unavailable, Status::ok, Status::ok});
    CHECK(result.programmed == std::vector<unsigned>{256, 384, 384});
}

TEST_CASE("both audio fakes accept the shared monotonic clock") {
    using namespace mikrobi;
    CHECK(std::is_constructible_v<test::CaptureFake, test::Pool &, const hal::MonotonicClock &>);
    CHECK(std::is_constructible_v<test::PlaybackFake, test::Pool &, const hal::MonotonicClock &>);
}
