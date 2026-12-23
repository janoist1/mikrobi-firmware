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

// The times of ports::AudioPart: a new start 5 s after the last one, which blocks for up to 1.5 s.
TEST_CASE("audio that fails between its restarts is never healthy") {
    Health health;
    std::uint32_t faults = 0;
    std::uint64_t now = 0;
    for (int restart = 0; restart < 100; ++restart) {
        ++faults;
        for (int i = 0; i < 65; ++i, now += 100'000) { // It runs for 5 s of the 6.5 s.
            REQUIRE_FALSE(health.poll({i >= 15, faults, {}}, {now}));
        }
    }
}

TEST_CASE("one failed start of the audio still leaves time to be healthy within 30 s") {
    Health health;
    // Board 0.5 s, failed start 1.5 s, pause 5 s, good start 1.5 s.
    constexpr std::uint64_t sounds = 8'500'000;
    bool healthy = false;
    std::uint64_t now = 500'000;
    for (; !healthy && now < 30'000'000; now += 100'000) {
        healthy = health.poll({now >= sounds, now >= 2'000'000 ? 1U : 0U, {}}, {now});
    }
    CHECK(healthy);
}
