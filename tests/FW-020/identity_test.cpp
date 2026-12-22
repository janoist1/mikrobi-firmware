#include "device.hpp"

using namespace mikrobi::session;
namespace w = mikrobi::wire;
using session_test::closed;
using session_test::Device;

namespace {
// End the turn at the given time with advice to listen again.
Tag advised(Device &d, Clock now) {
    auto &t = d.turn;
    if (t.state().phase == Phase::capture) {
        t.step(now, Stop{t.tag()});
    }
    const auto out = d.peer(now, w::TurnEnd{"failed", "listen"}, now);
    REQUIRE(out.size == 1);
    REQUIRE(out.items[0].effect == Effect::complete);
    return out.items[0].tag;
}
// Play a whole answer and return its tag.
Tag drained(Device &d) {
    const auto playing = d.play();
    d.turn.step(1, Rendered{playing, 480});
    d.peer(1, w::MediaEnd{1, 480}, 1, 2);
    d.turn.step(1, Report{playing, {1, 480, 0, 0, true}});
    return playing;
}
void discarded(const Actions &out) {
    CHECK(out.result == Result::discard);
    CHECK(out.size == 0);
}
void openers(Turn &t, Clock now, const Tag &seen, Result result) {
    CHECK(t.step(now, Wake{seen}).result == result);
    CHECK(t.step(now, Notice{seen}).result == result);
    CHECK(t.step(now, Start{seen}).result == result);
}
} // namespace

TEST_CASE("session openers need the connection and epoch they were observed in") {
    Device d;
    auto &t = d.turn;
    SUBCASE("replacement connection") {
        advised(d, 1);
        const auto seen = t.tag();
        t.step(2, Disconnected{1});
        openers(t, 3, seen, Result::discard);
        t.step(4, Connected{2, "s2"});
        openers(t, 5, seen, Result::discard);
        CHECK(t.state().phase == Phase::idle);
        CHECK(t.state().turn == 0);
        CHECK(t.step(6, Wake{t.tag()}).items[0].effect == Effect::reserve);
    }
    SUBCASE("observed during the turn") {
        t.step(1, Stop{t.tag()});
        REQUIRE(t.state().phase == Phase::thinking);
        const auto seen = t.tag();
        SUBCASE("completed") { advised(d, 2); }
        SUBCASE("still waiting for the settlement") { t.step(2, Abort{seen}); }
        const auto phase = t.state().phase;
        openers(t, 3, seen, Result::discard);
        CHECK(t.state().phase == phase);
    }
    SUBCASE("a turn opened and ended since") {
        advised(d, 1);
        const auto seen = t.tag();
        t.step(2, Notice{seen});
        d.peer(3, w::TurnEnd{"failed", "idle"}, 3);
        REQUIRE(t.state().phase == Phase::idle);
        openers(t, 4, seen, Result::discard);
    }
    SUBCASE("the user withdrew a start since") {
        advised(d, 1);
        const auto seen = t.tag();
        t.step(2, Start{seen});
        t.step(3, Abort{t.tag()});
        openers(t, 4, seen, Result::discard);
        CHECK(t.state().phase == Phase::idle);
    }
    SUBCASE("a refused opener stays valid through the settlement") {
        const auto sent = t.step(1, Abort{t.tag()}).items[1];
        const auto seen = t.tag();
        openers(t, 2, seen, Result::retry);
        t.step(3, Written{sent.tag, sent.effect, 3});
        d.peer(4, w::Cancelled{}, 4);
        CHECK(t.step(5, Start{seen}).result == Result::accept);
        CHECK(t.state().phase == Phase::queued);
    }
}

TEST_CASE("session stop press ends the resume that overtook it") {
    Device d;
    auto &t = d.turn;
    const auto playing = drained(d);
    const auto advice = advised(d, 2);
    const auto idle = t.tag();
    const Abort press{playing, Cause::button, 0};
    t.step(3, Start{advice, Origin::resume});
    REQUIRE(t.state().phase == Phase::queued);
    const auto resume = t.tag();
    SUBCASE("resume still queued") {
        CHECK(t.step(4, press).result == Result::accept);
        CHECK(t.state().phase == Phase::idle);
        discarded(t.step(5, Commit{resume, true}));
        discarded(t.step(5, Start{advice, Origin::resume}));
        // The press is older than this start, so the start still counts.
        CHECK(t.step(6, Start{idle}).result == Result::accept);
        discarded(t.step(7, press));
        CHECK(t.step(8, Commit{t.tag(), true}).size == 1);
    }
    SUBCASE("resume already committed") {
        t.step(4, Commit{resume, true});
        REQUIRE(t.state().phase == Phase::capture);
        const auto out = t.step(5, press);
        REQUIRE(out.size == 2);
        CHECK(out.items[0].effect == Effect::fence);
        CHECK(out.items[1].effect == Effect::cancel);
        CHECK(t.next_deadline() == Turn::local_trigger_us);
    }
    SUBCASE("the user started again before the press arrived") {
        CHECK(t.step(4, Start{idle}).result == Result::accept);
        discarded(t.step(5, press));
        const auto out = t.step(6, Commit{resume, true});
        REQUIRE(out.size == 1);
        CHECK(std::get<w::ListenOpen>(out.items[0].detail).origin == "button");
        discarded(t.step(7, press));
        CHECK(t.state().phase == Phase::capture);
    }
    SUBCASE("failure of the finished stream") {
        discarded(t.step(4, Abort{playing, Cause::timeout}));
        discarded(t.step(4, Abort{resume, Cause::button, 5}));
        CHECK(t.state().phase == Phase::queued);
        CHECK(t.tag().epoch == resume.epoch);
    }
    SUBCASE("press of another connection") {
        auto foreign = press;
        ++foreign.tag.generation;
        discarded(t.step(4, foreign));
        CHECK(t.state().phase == Phase::queued);
    }
}

TEST_CASE("session stop press ends the advice before the resume asks for it") {
    Device d;
    auto &t = d.turn;
    const auto playing = drained(d);
    const auto advice = advised(d, 2);
    const auto idle = t.tag();
    const Abort press{playing, Cause::button, 0};
    CHECK(t.step(3, press).result == Result::accept);
    discarded(t.step(3, press));
    discarded(t.step(4, Start{advice, Origin::resume}));
    CHECK(t.step(5, Start{idle}).result == Result::accept);
}

TEST_CASE("session judges crossed writes by completion however late they arrive") {
    Device d;
    auto &t = d.turn;
    t.step(0, Writer{1, true});
    t.step(0, Abort{t.tag()});
    d.peer(2'000, w::Cancel{"timeout"}, 2'000);
    const auto sent = t.step(50'000, Writer{1, false});
    REQUIRE(sent.size == 2);
    const auto done = [&](std::size_t i, Clock at) {
        return Written{sent.items[i].tag, sent.items[i].effect, at};
    };
    SUBCASE("both before the trigger") {
        CHECK(t.step(63'000, done(0, 53'000)).result == Result::accept);
        CHECK(t.step(63'000, done(1, 54'000)).result == Result::accept);
        CHECK(t.next_deadline() == 1'053'000);
    }
    SUBCASE("both between trigger and limit") {
        CHECK(t.step(80'000, done(0, 70'000)).result == Result::accept);
        CHECK(t.step(80'000, done(1, 72'000)).result == Result::accept);
        CHECK(t.next_deadline() == 1'070'000);
    }
    SUBCASE("a frame observed in time comes first") {
        CHECK(t.step(63'000, Rejected{{1, 1, 0}, w::Status::discard, 52'000}).result ==
              Result::discard);
        CHECK(t.step(63'000, done(0, 53'000)).result == Result::accept);
        CHECK(t.step(63'000, done(1, 54'000)).result == Result::accept);
        CHECK(t.state().online);
    }
    SUBCASE("the second never completed") {
        CHECK(t.step(63'000, done(0, 53'000)).result == Result::accept);
        CHECK(t.next_deadline() == 2'000 + Turn::local_trigger_us);
        closed(t.step(63'000, Tick{}));
    }
    SUBCASE("a frame observed after the trigger cannot defer it") {
        closed(t.step(63'000, Rejected{{1, 1, 0}, w::Status::discard, 60'000}));
    }
    SUBCASE("answer completion cannot overtake the cancel") {
        discarded(t.step(55'000, done(1, 54'000)));
        CHECK(t.next_deadline() == Turn::local_trigger_us);
        CHECK(t.step(55'000, done(0, 53'000)).result == Result::accept);
        CHECK(t.step(55'000, done(1, 54'000)).result == Result::accept);
    }
}

TEST_CASE("session accepts an answer ahead of a late completion stamp") {
    Device d;
    auto &t = d.turn;
    const auto sent = t.step(500, Abort{t.tag()}).items[1];
    t.step(1'000, Written{sent.tag, sent.effect, 1'000});
    SUBCASE("after the handoff") {
        CHECK(d.peer(1'000, w::Cancelled{}, 995).result == Result::accept);
        CHECK(t.state().settled == 1);
    }
    SUBCASE("before the handoff") {
        discarded(d.peer(1'000, w::Cancelled{}, 499));
        CHECK(t.state().phase == Phase::waiting);
    }
}

TEST_CASE("session discards cues of retired streams only") {
    Device d;
    auto &t = d.turn;
    t.step(0, Stop{t.tag()});
    d.peer(0, w::ReplyBegin{"answer"}, 0);
    d.peer(0, w::MediaBegin{"filler"}, 0, 2);
    const auto cue = [&](Count stream) { return d.peer(1, w::Cue{0, "ok", {}}, 1, stream); };
    d.peer(0, w::MediaEnd{}, 0, 2);
    SUBCASE("draining stream") { CHECK(cue(2).result == Result::close); }
    SUBCASE("retired") {
        t.step(0, Report{t.tag(), {0, 0, 0, 0, true}});
        REQUIRE(t.state().phase == Phase::reply);
        discarded(cue(2));
        SUBCASE("future") { CHECK(cue(4).result == Result::close); }
        SUBCASE("wrong parity") { CHECK(cue(1).result == Result::close); }
        SUBCASE("during the answer") {
            d.peer(1, w::MediaBegin{"answer"}, 1, 4);
            discarded(cue(2));
            CHECK(cue(4).items[0].effect == Effect::cue);
        }
    }
}

TEST_CASE("session routes the server close through the stream boundary") {
    Device d;
    auto &t = d.turn;
    w::Streams streams(w::Sender::device);
    REQUIRE(streams.reset({0, 512, 20, 20, {}, "fresh", 0}));
    const auto up = t.tag();
    REQUIRE(streams.open(w::Sender::device, up.turn, up.stream) == w::Status::accept);
    w::HeaderBytes header;
    REQUIRE(w::write_header({up.stream}, header));
    const std::string packet(reinterpret_cast<const char *>(header.data()), header.size());
    // As the header of Turn says: withdraw names the call, a fatal status goes back.
    const auto close = [&](Count packets, Count samples) {
        const auto out = d.peer(1, w::ListenClose{"endpoint", packets, samples}, 1, up.stream);
        REQUIRE(out.size == 1);
        const auto &a = out.items[0];
        REQUIRE(a.effect == Effect::withdraw);
        const auto status = streams.close(w::Sender::server, a.tag.turn, a.tag.stream,
                                          std::get<w::ListenClose>(a.detail));
        return status == w::Status::accept ? Actions{} : t.step(1, Rejected{a.tag, status, 1});
    };
    const auto rejected = [&](const Actions &out) {
        REQUIRE(out.result == Result::close);
        REQUIRE(out.size == 2);
        CHECK(out.items[0].effect == Effect::fence);
        CHECK(std::get<Count>(out.items[1].detail) == 1002);
    };
    SUBCASE("nothing committed") { rejected(close(1, 320)); }
    SUBCASE("counts a packet that is still queued") {
        t.step(0, Writer{1, true});
        REQUIRE(t.step(0, Upload{up, 0}).result == Result::queued);
        rejected(close(1, 320));
    }
    SUBCASE("committed prefix") {
        REQUIRE(t.step(0, Upload{up, 0}).size == 1);
        w::Frame frame;
        REQUIRE(streams.packet(w::Sender::device, packet + "H", frame) == w::Status::accept);
        CHECK(close(1, 320).result == Result::accept);
        CHECK(t.state().phase == Phase::thinking);
    }
}

TEST_CASE("session reports ignored local input as discarded") {
    Device d;
    auto &t = d.turn;
    discarded(t.step(0, Connected{2, "s2"}));
    CHECK(t.state().generation == 1);
    discarded(t.step(0, Packet{0, {2}}));
    discarded(t.step(0, Disconnected{0}));
    discarded(t.step(0, Play{t.tag()}));
    auto stale = t.tag();
    stale.token = 0;
    discarded(t.step(0, Upload{stale}));
    discarded(t.step(0, Stop{stale}));
    CHECK(t.step(0, Tick{}).result == Result::accept);
    advised(d, 1);
    t.step(2, Start{t.tag()});
    discarded(t.step(3, Commit{t.tag(), true, false, 8001}));
    CHECK(t.step(3, Commit{t.tag(), false}).result == Result::retry);
    CHECK(t.step(3, Commit{t.tag(), true, false, 8000}).size == 1);
}
