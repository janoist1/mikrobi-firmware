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

void check_retry(const Action &retry, Clock generation) {
    REQUIRE(retry.effect == Effect::retry_capture);
    CHECK(retry.tag.generation == generation);
    CHECK(retry.tag.turn == 0);
    CHECK(retry.tag.stream == 0);
    const auto &error = std::get<w::Error>(retry.detail);
    CHECK(error.code == "retry_capture");
    CHECK_FALSE(error.fatal);
    w::Codec codec;
    std::array<char, 256> bytes{};
    std::size_t written{};
    const w::Event event{"s1", retry.tag.turn, retry.tag.stream, error};
    CHECK(codec.encode(w::Sender::device, {{}, "s1"}, event, bytes.data(), bytes.size(), written) ==
          w::Status::accept);
}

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
        const auto trigger = t.next_deadline();
        REQUIRE(trigger.has_value());
        const auto late_wake = *trigger + 20'000;
        const auto dispatch = late_wake + 10'000;
        closed(t.step(dispatch, Tick{}));
        CHECK(dispatch + 10'000 <= 100'000);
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
    SUBCASE("crossed cancel cannot restart the local budget") {
        t.step(10'000, Abort{t.tag(), Cause::button, 0});
        d.peer(50'000, w::Cancel{"timeout"}, 40'000);
        check_wake();
    }
    SUBCASE("future detection cannot extend the budget") {
        t.step(10'000, Abort{t.tag(), Cause::button, 20'000});
        CHECK(t.state().phase == Phase::capture);
        CHECK_FALSE(t.next_deadline().has_value());
    }
    SUBCASE("already due at dispatch") {
        const auto out = d.peer(60'000, w::Cancel{"timeout"}, 0);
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
        CHECK(t.next_deadline() == Turn::local_trigger_us);
        CHECK(d.peer(2, w::Cancelled{}, 2).result == Result::discard);
        closed(t.step(95'000, Tick{}));
    }
    SUBCASE("cancelled prefix wedges") {
        d.peer(0, w::Cancel{"timeout"}, 0);
        t.step(1, Writer{1, true});
        CHECK(t.next_deadline() == Turn::local_trigger_us);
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
        CHECK(t.next_deadline() == 1 + Turn::local_trigger_us);
        CHECK(t.step(80'000, Written{first.tag, first.effect, 74'000}).result == Result::accept);
        CHECK(t.step(80'000, Written{first.tag, first.effect, 75'000}).result == Result::discard);
        CHECK(t.next_deadline() == 1'074'000);
    }
    SUBCASE("crossed writes retain independent receipt times") {
        const auto first = t.step(0, Abort{t.tag()}).items[1];
        const auto second = d.peer(11'000, w::Cancel{"timeout"}, 10'000).items[0];
        CHECK(t.next_deadline() == Turn::local_trigger_us);
        t.step(12'000, Written{first.tag, first.effect, 12'000});
        CHECK(t.next_deadline() == 10'000 + Turn::local_trigger_us);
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
        CHECK(t.next_deadline() == 1 + Turn::local_trigger_us);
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
        CHECK(t.next_deadline() == 4 + Turn::local_trigger_us);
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

TEST_CASE("session button follows a committed turn across phase changes") {
    Device d;
    auto &t = d.turn;
    const auto upload = t.tag();
    REQUIRE(d.peer(5'000, w::ListenClose{"endpoint"}, 0, 1).result == Result::accept);
    REQUIRE(t.state().phase == Phase::thinking);
    SUBCASE("endpoint dispatched before button") {
        CHECK(t.step(6'000, Abort{upload, Cause::media_gap, 1'000}).size == 0);
    }
    SUBCASE("playback started before button dispatch") {
        d.peer(6'000, w::ReplyBegin{"answer"}, 6'000);
        d.peer(7'000, w::MediaBegin{"answer"}, 7'000, 2);
        t.step(8'000, Play{t.tag()});
        REQUIRE(t.state().phase == Phase::playing);
    }
    const bool playing = t.state().phase == Phase::playing;
    const auto out = t.step(11'000, Abort{upload, Cause::button, 1'000});
    REQUIRE(out.size == 2);
    CHECK(out.items[0].effect == Effect::fence);
    CHECK(out.items[1].effect == Effect::cancel);
    CHECK(std::get<w::Cancel>(out.items[1].detail).reason == "button");
    CHECK(t.state().phase == Phase::waiting);
    CHECK(t.next_deadline() == 1'000 + Turn::local_trigger_us);
    CHECK(d.speaker.calls == (playing ? 1 : 0));
    CHECK(t.step(12'000, Abort{upload}).size == 0);
}

TEST_CASE("session button retry waits for settlement and a fresh tail") {
    Device d;
    auto &t = d.turn;
    const auto old = t.tag();
    const auto cancel = t.step(0, Abort{old}).items[1];
    CHECK(t.step(1, Start{}).result == Result::retry);
    t.step(2, Written{cancel.tag, cancel.effect, 2});
    CHECK(t.step(3, Start{}).result == Result::retry);
    CHECK(t.step(3, Start{Origin::resume, old}).result != Result::retry);
    CHECK(t.state().phase == Phase::waiting);
    CHECK(t.tag().token == old.token);
    CHECK(t.step(4, Commit{t.tag(), true}).size == 0);
    REQUIRE(d.peer(5, w::Cancelled{}, 5).result == Result::accept);
    CHECK(t.state().phase == Phase::idle);
    t.step(6, Start{});
    const auto withdrawn = t.tag();
    t.step(7, Abort{withdrawn});
    t.step(8, Start{});
    const auto fresh = t.tag();
    REQUIRE(fresh.token > withdrawn.token);
    t.step(9, Abort{withdrawn});
    CHECK(t.state().phase == Phase::queued);
    CHECK(t.step(10, Commit{withdrawn, true}).size == 0);
    CHECK(t.step(11, Commit{fresh, false}).size == 0);
    REQUIRE(t.step(12, Commit{fresh, true}).size == 1);
    CHECK(t.state().turn == 2);
    CHECK(t.step(13, Abort{old}).size == 0);
    CHECK(t.state().phase == Phase::capture);
}

TEST_CASE("session upload overflow signals retry before cancellation") {
    Device d;
    auto &t = d.turn;
    const auto key = t.tag();
    t.step(0, Writer{1, true});
    for (Count i = 0; i < 10; ++i) {
        REQUIRE(t.step(i * 20'000, Upload{key, i}).result == Result::queued);
    }
    const auto overflow = t.step(200'000, Upload{key, 10});
    REQUIRE(overflow.size == 1);
    CHECK(overflow.items[0].effect == Effect::fence);
    REQUIRE(t.state().phase == Phase::waiting);
    CHECK(t.step(201'000, Upload{key, 11}).size == 0);
    const auto batch = t.step(210'000, Writer{1, false});
    REQUIRE(batch.size == 2);
    check_retry(batch.items[0], key.generation);
    const auto &cancel = batch.items[1];
    REQUIRE(cancel.effect == Effect::cancel);
    CHECK(cancel.tag.turn == key.turn);
    CHECK(std::get<w::Cancel>(cancel.detail).reason == "backpressure");
    CHECK(t.next_deadline() == 200'000 + Turn::local_trigger_us);
    SUBCASE("writer stalls on the retry") {
        t.step(211'000, Writer{1, true});
        closed(t.step(200'000 + Turn::local_trigger_us, Tick{}));
    }
    SUBCASE("cancel committed after the retry") {
        t.step(220'000, Written{cancel.tag, cancel.effect, 218'000});
        CHECK(t.next_deadline() == 1'218'000);
        CHECK(t.step(221'000, Writer{1, false}).size == 0);
        CHECK(d.peer(222'000, w::Cancelled{}, 222'000).result == Result::accept);
        CHECK(t.state().settled == 1);
    }
}
