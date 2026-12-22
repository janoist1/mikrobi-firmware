#include "synchronous.hpp"

using namespace mikrobi::session;
namespace w = mikrobi::wire;

namespace {
void expect_abort(const Actions &out) {
    REQUIRE(out.size == 1);
    CHECK(out.result == Result::close);
    CHECK(out.items[0].effect == Effect::close);
    CHECK(std::get<w::Count>(out.items[0].detail) == 0);
}

void start(Turn &turn, bool blocked) {
    turn.step(0, Connected{1, "s1"});
    turn.step(0, Start{turn.tag()});
    turn.step(0, Commit{turn.tag(), true});
    turn.step(0, Writer{1, blocked});
    const auto out = turn.step(0, Abort{turn.tag()});
    REQUIRE(out.size == (blocked ? 1 : 2));
    REQUIRE(out.items[0].effect == Effect::fence);
    if (!blocked) {
        REQUIRE(out.items[1].effect == Effect::cancel);
        session_test::complete(turn, 0, out);
    }
}
} // namespace

TEST_CASE("session keeps the full peer window on late wakes") {
    session_test::Speaker speaker;
    Turn turn{speaker};
    SUBCASE("local abort tolerates 20 ms wake lag") {
        start(turn, true);
        const auto trigger = turn.next_deadline();
        REQUIRE(trigger.has_value());
        const auto wake = *trigger + 20'000;
        CHECK(wake < 100'000);
        expect_abort(turn.step(wake, Tick{}));
    }
    SUBCASE("missing answer closes only after the full window") {
        start(turn, false);
        CHECK(turn.next_deadline() == 1'000'000);
        CHECK(turn.step(999'999, Tick{}).size == 0);
        expect_abort(turn.step(1'005'000, Tick{}));
    }
    CHECK_FALSE(turn.state().online);
    CHECK_FALSE(turn.next_deadline().has_value());
}

TEST_CASE("session judges delayed answers by observation time") {
    session_test::Speaker speaker;
    Turn turn{speaker};
    start(turn, true);
    const auto sent = turn.step(10'000, Writer{1, false});
    REQUIRE(sent.size == 1);
    REQUIRE(sent.items[0].effect == Effect::cancel);
    session_test::complete(turn, 10'000, sent);
    const w::Event ack{"s1", 1, 0, w::Cancelled{}};
    constexpr auto poll = 1'015'000;
    SUBCASE("observation outside the possible interval") {
        CHECK(turn.step(10'000, Peer{1, ack, 9'999}).result == Result::discard);
        CHECK(turn.step(10'000, Peer{1, ack, 10'001}).result == Result::discard);
        CHECK(turn.step(10'000, Peer{1, ack, 1'010'000}).result == Result::discard);
        CHECK(turn.state().phase == Phase::waiting);
    }
    SUBCASE("observed one microsecond before expiry") {
        const auto out = turn.step(poll, Peer{1, ack, 1'009'999});
        CHECK(out.size == 0);
        CHECK(out.result == Result::accept);
        CHECK(turn.state().settled == 1);
        CHECK_FALSE(turn.next_deadline().has_value());
        CHECK(turn.step(poll, Tick{}).size == 0);
        CHECK(turn.state().online);
    }
    SUBCASE("observed at expiry") { expect_abort(turn.step(poll, Peer{1, ack, 1'010'000})); }
    SUBCASE("old socket cannot defer expiry") {
        expect_abort(turn.step(poll, Peer{0, ack, 1'009'999}));
    }
    SUBCASE("different turn cannot defer expiry") {
        const w::Event other{"s1", 2, 0, w::Cancelled{}};
        expect_abort(turn.step(poll, Peer{1, other, 1'009'999}));
    }
    SUBCASE("different session cannot defer expiry") {
        const w::Event other{"s2", 1, 0, w::Cancelled{}};
        expect_abort(turn.step(poll, Peer{1, other, 1'009'999}));
    }
    SUBCASE("crossed local write still uses poll time") {
        turn.step(965'000, Writer{1, true});
        const w::Event crossed{"s1", 1, 0, w::Cancel{"button"}};
        turn.step(965'000, Peer{1, crossed});
        SUBCASE("local write is still pending") {
            CHECK(turn.step(poll, Peer{1, ack, 1'009'999}).result == Result::accept);
            CHECK(turn.next_deadline() == 1'025'000);
            expect_abort(turn.step(1'025'000, Tick{}));
        }
        SUBCASE("local write is already due") {
            // Frames count from observation. The timer that is due closes behind them.
            CHECK(turn.step(1'025'000, Peer{1, ack, 1'009'999}).result == Result::accept);
            expect_abort(turn.step(1'025'000, Tick{}));
        }
    }
}
