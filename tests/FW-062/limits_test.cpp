#include <doctest.h>

#include "mikrobi/session/limits.hpp"

using namespace mikrobi::session;

namespace {
constexpr Clock second = 1'000'000;

State state(Phase phase, Count turn = 1, Count playback = 0) {
    State out;
    out.phase = phase;
    out.online = true;
    out.generation = 1;
    out.turn = turn;
    out.playback = playback;
    return out;
}
} // namespace

TEST_CASE("each wait of a turn ends exactly at its limit") {
    struct Case {
        Phase phase{};
        Clock limit{};
    };
    for (const auto &item :
         {Case{Phase::queued, 30 * second}, Case{Phase::reserved, 30 * second},
          Case{Phase::capture, 30 * second}, Case{Phase::thinking, 30 * second},
          Case{Phase::reply, 30 * second}, Case{Phase::buffering, 30 * second},
          Case{Phase::playing, 600 * second}, Case{Phase::draining, 600 * second}}) {
        CAPTURE(static_cast<int>(item.phase));
        Limits limits;
        CHECK_FALSE(limits.expired(state(item.phase), 5));
        CHECK(limits.next_deadline() == 5 + item.limit);
        CHECK_FALSE(limits.expired(state(item.phase), 4 + item.limit));
        CHECK(limits.expired(state(item.phase), 5 + item.limit));
    }
}

TEST_CASE("an idle robot and the settlement of a cancel have no limit here") {
    for (const auto phase : {Phase::idle, Phase::waiting}) {
        Limits limits;
        CHECK_FALSE(limits.expired(state(phase), 0));
        CHECK_FALSE(limits.next_deadline());
        CHECK_FALSE(limits.expired(state(phase), 10'000 * second));
    }
}

TEST_CASE("the wait for reply audio is one period across its phases") {
    Limits limits;
    CHECK_FALSE(limits.expired(state(Phase::thinking), 0));
    CHECK_FALSE(limits.expired(state(Phase::reply), 10 * second));
    CHECK_FALSE(limits.expired(state(Phase::buffering, 1, 2), 20 * second));
    CHECK(limits.expired(state(Phase::buffering, 1, 2), 30 * second));
}

TEST_CASE("draining continues the period of its stream and the next stream starts its own") {
    Limits limits;
    CHECK_FALSE(limits.expired(state(Phase::playing, 1, 2), 0));
    CHECK_FALSE(limits.expired(state(Phase::draining, 1, 2), 599 * second));
    // Nobody looked while the filler ended and the answer began to play.
    CHECK_FALSE(limits.expired(state(Phase::playing, 1, 4), 600 * second));
    CHECK_FALSE(limits.expired(state(Phase::draining, 1, 4), 1199 * second));
    CHECK(limits.expired(state(Phase::draining, 1, 4), 1200 * second));
}

TEST_CASE("a new turn or session in the same phase starts a new period") {
    Limits limits;
    CHECK_FALSE(limits.expired(state(Phase::thinking, 1), 0));
    CHECK_FALSE(limits.expired(state(Phase::thinking, 2), 30 * second));
    auto other = state(Phase::thinking, 2);
    other.generation = 2;
    CHECK_FALSE(limits.expired(other, 60 * second));
    CHECK(limits.expired(other, 90 * second));
}
