#include "mikrobi/session/turn.hpp"
#include <doctest.h>

using namespace mikrobi::session;
namespace w = mikrobi::wire;

namespace {
struct Output final : Speaker {
    Tag muted{};
    Count calls{}, extra{};
    Count mute(Tag key, Count reported) noexcept override {
        muted = key;
        ++calls;
        return reported + extra;
    }
};

struct Device {
    Output speaker;
    Turn turn{speaker};
    Device() {
        turn.step(0, Connected{1, "s1"});
        turn.step(0, Start{});
        turn.step(0, Commit{turn.tag(), true});
    }
    Actions peer(Clock now, w::Body body, Clock observed, Count stream = 0) {
        const w::Event msg{"s1", turn.state().turn, stream, body};
        return turn.step(now, Peer{1, msg, observed});
    }
    Tag play() {
        turn.step(0, Stop{turn.tag()});
        peer(0, w::ReplyBegin{"answer"}, 0);
        peer(0, w::MediaBegin{"answer"}, 0, 2);
        turn.step(0, Play{turn.tag()});
        REQUIRE(turn.state().phase == Phase::playing);
        return turn.tag();
    }
};

void closed(const Actions &out) {
    REQUIRE(out.result == Result::close);
    REQUIRE(out.size > 0);
    const auto &last = out.items[out.size - 1];
    REQUIRE(last.effect == Effect::close);
    CHECK(std::get<Count>(last.detail) == 0);
}
} // namespace

TEST_CASE("session counts dispatch lag in the local budget") {
    Device d;
    auto &t = d.turn;
    t.step(0, Writer{1, true});
    const auto check_wake = [&] {
        REQUIRE(t.next_deadline() == 75'000);
        const auto wake = *t.next_deadline() + 20'000;
        CHECK(wake + 5'000 <= 100'000);
        closed(t.step(wake, Tick{}));
    };
    SUBCASE("button detection") {
        t.step(10'000, Abort{t.tag(), Cause::button, 0});
        check_wake();
    }
    SUBCASE("peer receipt") {
        d.peer(10'000, w::Cancel{"timeout"}, 0);
        check_wake();
    }
    SUBCASE("media detection") {
        t.step(10'000, Rejected{t.tag(), w::Status::media_gap, 0});
        check_wake();
    }
    SUBCASE("future detection cannot extend the budget") {
        t.step(10'000, Abort{t.tag(), Cause::button, 20'000});
        CHECK(t.state().phase == Phase::capture);
        CHECK_FALSE(t.next_deadline().has_value());
    }
    SUBCASE("already due at dispatch") {
        const auto out = d.peer(75'000, w::Cancel{"timeout"}, 0);
        closed(out);
        REQUIRE(out.size == 2);
        CHECK(out.items[0].effect == Effect::fence);
    }
}

TEST_CASE("session times partial writes through the last byte") {
    Device d;
    auto &t = d.turn;
    SUBCASE("cancel prefix wedges") {
        t.step(0, Abort{t.tag()});
        t.step(1, Writer{1, true});
        CHECK(t.next_deadline() == 75'000);
        CHECK(d.peer(2, w::Cancelled{}, 2).result == Result::discard);
        closed(t.step(95'000, Tick{}));
    }
    SUBCASE("cancelled prefix wedges") {
        d.peer(0, w::Cancel{"timeout"}, 0);
        t.step(1, Writer{1, true});
        CHECK(t.next_deadline() == 75'000);
        closed(t.step(95'000, Tick{}));
    }
    SUBCASE("full window starts at completion even on late dispatch") {
        const auto action = t.step(0, Abort{t.tag()}).items[1];
        t.step(12'000, Written{action.tag, action.effect, 8'000});
        CHECK(t.next_deadline() == 1'008'000);
        CHECK(d.peer(1'012'000, w::Cancelled{}, 1'007'999).result == Result::accept);
        CHECK(t.state().settled == 1);
    }
    SUBCASE("write missing its local limit cannot start the peer clock") {
        const auto first = t.step(0, Abort{t.tag()}).items[1];
        closed(t.step(100'001, Written{first.tag, first.effect, 100'001}));
    }
    SUBCASE("old or impossible callbacks cannot disarm the timer") {
        const auto first = t.step(1, Abort{t.tag()}).items[1];
        CHECK(t.step(2, Written{first.tag, first.effect, 0}).result == Result::discard);
        CHECK(t.step(2, Written{first.tag, first.effect, 3}).result == Result::discard);
        CHECK(t.step(2, Written{first.tag, Effect::cancelled, 2}).result == Result::discard);
        CHECK(t.next_deadline() == 75'001);
        CHECK(t.step(80'000, Written{first.tag, first.effect, 74'000}).result == Result::accept);
        CHECK(t.step(80'000, Written{first.tag, first.effect, 75'000}).result == Result::discard);
        CHECK(t.next_deadline() == 1'074'000);
    }
    SUBCASE("crossed writes retain independent receipt times") {
        const auto first = t.step(0, Abort{t.tag()}).items[1];
        const auto second = d.peer(11'000, w::Cancel{"timeout"}, 10'000).items[0];
        CHECK(t.next_deadline() == 75'000);
        t.step(12'000, Written{first.tag, first.effect, 12'000});
        CHECK(t.next_deadline() == 85'000);
        t.step(13'000, Written{second.tag, second.effect, 13'000});
        CHECK(t.next_deadline() == 1'012'000);
    }
}

TEST_CASE("session drains observed frames before expiring an answer") {
    Device d;
    auto &t = d.turn;
    d.play();
    const auto action = t.step(0, Abort{t.tag()}).items[1];
    t.step(0, Written{action.tag, action.effect, 0});
    constexpr auto poll = 1'005'000;
    SUBCASE("crossed turn end") {
        CHECK(d.peer(poll, w::TurnEnd{"failed", "idle"}, 995'000).result == Result::discard);
    }
    SUBCASE("retired packet") {
        CHECK(t.step(poll, Packet{1, {2}, 995'000}).result == Result::discard);
    }
    SUBCASE("discarded stream control") {
        const auto out = t.step(poll, Rejected{{1, 1, 2}, w::Status::discard, 995'000});
        CHECK(out.result == Result::discard);
    }
    SUBCASE("crossed answer write also observed before the poll") {
        const auto ack = d.peer(961'000, w::Cancel{"timeout"}, 960'000).items[0];
        CHECK(t.step(poll, Written{ack.tag, ack.effect, 980'000}).result == Result::accept);
    }
    SUBCASE("no following answer") {
        d.peer(poll, w::TurnEnd{"failed", "idle"}, 995'000);
        closed(t.step(poll, Tick{}));
        return;
    }
    CHECK(d.peer(poll, w::Cancelled{}, 998'000).result == Result::accept);
    CHECK(t.state().settled == 1);
    CHECK(t.state().online);
    CHECK_FALSE(t.next_deadline().has_value());
}

TEST_CASE("session rejects delayed gaps and completions across reuse") {
    Device d;
    auto &t = d.turn;
    const auto old = d.play();
    const auto sent = t.step(0, Abort{old}).items[1];
    const Written done{sent.tag, sent.effect, 1};
    SUBCASE("notice reuses the capture token in the same tick") {
        t.step(1, done);
        d.peer(1, w::Cancelled{}, 1);
        t.step(1, Notice{});
        const auto next = t.step(1, Abort{t.tag()}).items[1];
        REQUIRE(next.tag.token == done.tag.token);
        REQUIRE(next.tag.turn == 2);
        CHECK(t.step(1, done).result == Result::discard);
        CHECK(t.next_deadline() == 75'001);
    }
    SUBCASE("retry capture") {
        SUBCASE("disconnect before completion") {
            t.step(1, Disconnected{1});
            CHECK_FALSE(t.next_deadline().has_value());
            t.step(1, Connected{2, "s2"});
        }
        SUBCASE("next turn on the same connection") {
            t.step(1, done);
            d.peer(2, w::Cancelled{}, 2);
        }
        t.step(2, Start{});
        t.step(2, Commit{t.tag(), true});
        REQUIRE(t.state().phase == Phase::capture);
        CHECK(t.step(3, Rejected{old, w::Status::media_gap}).size == 0);
        auto wrong = t.tag();
        wrong.stream += 2;
        CHECK(t.step(3, Rejected{wrong, w::Status::media_gap}).size == 0);
        REQUIRE(t.state().phase == Phase::capture);
        t.step(4, Abort{t.tag()});
        t.step(5, done);
        CHECK(t.next_deadline() == 75'004);
    }
}

TEST_CASE("session snapshots played at mute exactly once") {
    Device d;
    auto &t = d.turn;
    const auto key = d.play();
    t.step(0, Rendered{key, 240});
    d.speaker.extra = 240;
    SUBCASE("crossed button") {
        t.step(1, Abort{key});
        t.step(2, Rendered{key, 720});
    }
    SUBCASE("server first") {}
    SUBCASE("link loss") {
        t.step(1, Disconnected{1});
        CHECK(d.speaker.calls == 1);
        CHECK(d.speaker.muted.stream == 2);
        return;
    }
    const auto batch = d.peer(3, w::Cancel{"timeout"}, 3);
    REQUIRE(batch.size > 0);
    const auto &answer = batch.items[batch.size - 1];
    REQUIRE(answer.effect == Effect::cancelled);
    CHECK(std::get<w::Cancelled>(answer.detail).played == 480);
    CHECK(d.speaker.calls == 1);
    CHECK(d.speaker.muted.stream == key.stream);
    CHECK(d.speaker.muted.turn == key.turn);
    CHECK(d.peer(4, w::Cancel{"timeout"}, 4).size == 0);
    CHECK(d.speaker.calls == 1);
}

TEST_CASE("session signals retry until the peer answer is written") {
    Device d;
    auto &t = d.turn;
    t.step(0, Writer{1, true});
    d.peer(1, w::Cancel{"timeout"}, 1);
    t.step(2, Start{});
    const auto retry = t.tag();
    CHECK(t.step(3, Commit{retry, true}).result == Result::retry);
    const auto ack = t.step(4, Writer{1, false}).items[0];
    REQUIRE(ack.effect == Effect::cancelled);
    CHECK(t.step(5, Commit{retry, true}).result == Result::retry);
    CHECK(t.state().phase == Phase::queued);
    t.step(6, Written{ack.tag, ack.effect, 6});
    CHECK(t.step(7, Commit{retry, false}).size == 0);
    const auto open = t.step(8, Commit{retry, true});
    REQUIRE(open.size == 1);
    CHECK(open.items[0].effect == Effect::open);
    CHECK(open.items[0].tag.turn == 2);
}
