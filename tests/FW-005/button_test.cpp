#include <doctest.h>

#include "mikrobi/board/button.hpp"

#include <cstdint>
#include <vector>

namespace {
using mikrobi::board::Debouncer;
using mikrobi::board::Edge;
using mikrobi::hal::ButtonEdge;

struct Rig {
    Debouncer button{30'000};
    std::vector<Edge> edges;
    std::uint64_t time{};

    void sample(std::uint64_t at_us, bool down) {
        time = at_us;
        if (const auto edge = button.sample(down, {at_us})) {
            edges.push_back(*edge);
        }
    }
    void hold(bool down, std::uint64_t until_us) {
        while (time < until_us) {
            sample(time + 10'000, down);
        }
    }
};
} // namespace

TEST_CASE("a bouncing press and release give one edge each at the last change") {
    Rig rig;
    rig.sample(0, false);
    rig.hold(false, 100'000);
    CHECK(rig.edges.empty());
    for (const auto at : {101'000U, 103'000U, 106'000U}) {
        rig.sample(at, true);
        rig.sample(at + 1'000, false);
    }
    rig.sample(110'000, true);
    rig.sample(139'999, true);
    CHECK(rig.edges.empty());
    rig.sample(140'000, true); // Due at equality.
    REQUIRE(rig.edges.size() == 1);
    CHECK(rig.edges[0].edge == ButtonEdge::pressed);
    CHECK(rig.edges[0].at.us == 110'000);
    CHECK_FALSE(rig.edges[0].held_at_boot);

    rig.hold(true, 500'000);
    rig.sample(501'000, false);
    rig.sample(502'000, true);
    rig.sample(503'000, false);
    rig.hold(false, 600'000);
    REQUIRE(rig.edges.size() == 2);
    CHECK(rig.edges[1].edge == ButtonEdge::released);
    CHECK(rig.edges[1].at.us == 503'000);
}

TEST_CASE("a spike shorter than the debounce time is no press") {
    Rig rig;
    rig.sample(0, false);
    rig.hold(false, 50'000);
    rig.sample(51'000, true);
    rig.sample(80'999, true);
    rig.sample(81'000, false);
    rig.hold(false, 200'000);
    CHECK(rig.edges.empty());
}

TEST_CASE("a button held at boot is marked once and its release follows") {
    Rig rig;
    rig.sample(5'000, true);
    rig.hold(true, 100'000);
    REQUIRE(rig.edges.size() == 1);
    CHECK(rig.edges[0].edge == ButtonEdge::pressed);
    CHECK(rig.edges[0].at.us == 5'000);
    CHECK(rig.edges[0].held_at_boot);
    rig.hold(false, 200'000);
    rig.hold(true, 300'000);
    REQUIRE(rig.edges.size() == 3);
    CHECK(rig.edges[1].edge == ButtonEdge::released);
    CHECK_FALSE(rig.edges[1].held_at_boot);
    CHECK_FALSE(rig.edges[2].held_at_boot);
}

TEST_CASE("a button let go right after boot does not mark a later press") {
    Rig rig;
    rig.sample(0, true);
    rig.sample(10'000, false);
    rig.hold(false, 100'000);
    CHECK(rig.edges.empty());
    rig.hold(true, 200'000);
    REQUIRE(rig.edges.size() == 1);
    CHECK_FALSE(rig.edges[0].held_at_boot);
}

TEST_CASE("the point where a 32-bit microsecond timer wraps changes nothing") {
    constexpr std::uint64_t wrap = std::uint64_t{1} << 32;
    Rig rig;
    rig.sample(wrap - 100'000, false);
    rig.hold(false, wrap - 20'000);
    rig.sample(wrap - 15'000, true);
    rig.sample(wrap - 1, true);
    rig.sample(wrap + 14'999, true);
    CHECK(rig.edges.empty());
    rig.sample(wrap + 15'000, true);
    REQUIRE(rig.edges.size() == 1);
    CHECK(rig.edges[0].at.us == wrap - 15'000);
}
