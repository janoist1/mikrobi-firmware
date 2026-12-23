#include <doctest.h>

#include "mikrobi/startup/health.hpp"

using mikrobi::startup::Health;
using mikrobi::startup::Vitals;

namespace {
constexpr auto stable = Health::stable_us;
}

TEST_CASE("only a stable time with sound in both directions is healthy") {
    Health health;
    const Vitals sounding{true, 0, {}};
    CHECK_FALSE(health.poll({}, {5}));
    CHECK_FALSE(health.poll({}, {5 + stable})); // Silence never counts, however long.
    CHECK_FALSE(health.poll(sounding, {100 + stable}));
    CHECK_FALSE(health.poll(sounding, {99 + 2 * stable}));
    CHECK(health.poll(sounding, {100 + 2 * stable}));
}

TEST_CASE("a fault or a break in the sound starts the stable time again") {
    Health health;
    health.poll({true, 3, {}}, {0});
    REQUIRE(health.poll({true, 3, {}}, {stable}));
    CHECK_FALSE(health.poll({true, 4, {}}, {stable + 1}));
    CHECK_FALSE(health.poll({true, 4, {}}, {2 * stable}));
    REQUIRE(health.poll({true, 4, {}}, {2 * stable + 1}));
    CHECK_FALSE(health.poll({false, 4, {}}, {2 * stable + 2}));
    CHECK_FALSE(health.poll({true, 4, {}}, {2 * stable + 3}));
    CHECK(health.poll({true, 4, {}}, {3 * stable + 3}));
}
