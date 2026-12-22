#include "synchronous.hpp"
#include <limits>
#include <string>

namespace {
using namespace mikrobi::session;
namespace w = mikrobi::wire;
using E = Effect;
using P = Phase;

void expect(const Actions &out, std::initializer_list<E> effects) {
    REQUIRE(out.size == effects.size());
    std::size_t n = 0;
    for (auto e : effects) {
        CHECK(out.items[n++].effect == e);
    }
}
struct Robot {
    session_test::Speaker speaker;
    Turn turn{speaker};
    w::Clock now{};
    Robot() { send(Connected{1, "s1"}); }
    Actions send(const Input &in) {
        auto actions = turn.step(now, in);
        session_test::complete(turn, now, actions);
        REQUIRE(turn.state().invariant());
        return actions;
    }
    Actions peer(w::Body body, unsigned stream = 0) {
        const w::Event msg{turn.state().generation == 1 ? "s1" : "s2", turn.state().turn, stream,
                           body};
        return send(Peer{turn.state().generation, msg});
    }
    Tag tag() const { return turn.tag(); }
    void capture(bool manual = false) {
        send(Start{tag()});
        expect(send(Commit{tag(), true, manual}), {E::open});
    }
    void buffer(w::Text role = "answer") {
        capture();
        send(Stop{tag()});
        peer(w::ReplyBegin{"answer"});
        expect(peer(w::MediaBegin{role}, 2), {E::begin});
        REQUIRE(turn.state().phase == P::buffering);
    }
};

} // namespace

TEST_CASE("session greeting and wake wait for clean capture") {
    Robot r;
    expect(r.send(Wake{r.tag(), Detector::model_b, true}), {E::greeting});
    expect(r.send(Commit{r.tag(), true}), {});
    r.peer(w::ReplyBegin{"greeting"});
    r.peer(w::MediaBegin{"greeting"}, 2);
    expect(r.send(Start{r.tag()}), {});
    expect(r.send(Wake{r.tag(), Detector::model_a, false}), {});
    expect(r.send(Play{r.tag(), 7}), {E::play});
    CHECK(r.turn.state().phase == P::playing);
    r.peer(w::MediaEnd{1, 480}, 2);
    expect(r.send(Report{r.tag(), {1, 480, 0, 0, true}}), {E::report});
    expect(r.peer(w::TurnEnd{"ok", "listen"}), {E::complete});
    CHECK(r.turn.state().phase == P::idle);
    r.send(Start{r.tag(), Origin::resume});
    expect(r.send(Commit{r.tag(), false}), {});
    const auto opened = r.send(Commit{r.tag(), true, false, 160});
    expect(opened, {E::open});
    const auto open = std::get<w::ListenOpen>(opened.items[0].detail);
    CHECK(open.origin == "resume");
    CHECK(open.pre_samples == 160);
    CHECK(r.tag().turn == 2);
    CHECK(r.tag().stream == 1);
    expect(r.send(Vad{r.tag(), {160, false}}), {E::hint});
    CHECK(r.turn.state().phase == P::capture);
    expect(r.peer(w::MediaBegin{"answer"}, 4), {E::fence, E::close});

    Robot wake;
    expect(wake.send(Wake{wake.tag(), Detector::model_a, false}), {E::reserve});
    const auto ordinary = wake.send(Commit{wake.tag(), true});
    expect(ordinary, {E::open});
    CHECK(std::get<w::ListenOpen>(ordinary.items[0].detail).origin == "wake");
    CHECK(wake.tag().turn == 1);
}

TEST_CASE("session withdraws crossed closes and rejects contradictions") {
    Robot r;
    r.capture(true);
    const auto up = r.tag();
    r.send(Writer{1, true});
    CHECK(r.send(Upload{up, 4}).result == Result::queued);
    CHECK(r.send(Stop{up, 1, 320}).result == Result::queued);
    expect(r.send(Upload{up, 5}), {});
    SUBCASE("writer recovers first") {
        expect(r.send(Writer{1, false}), {E::upload, E::stop});
        expect(r.send(Upload{up, 6}), {});
    }
    SUBCASE("authoritative close arrives first") {
        expect(r.peer(w::ListenClose{"timeout"}, 1), {E::withdraw});
        expect(r.send(Writer{1, false}), {});
        expect(r.send(Stop{up}), {});
        expect(r.send(Vad{up, {320, true}}), {});
        CHECK(r.peer(w::ListenClose{"timeout"}, 1).result == Result::discard);
        CHECK(r.turn.state().phase == P::thinking);
        expect(r.peer(w::Transcript{"ok", true}), {E::transcript});
        expect(r.peer(w::ListenClose{"timeout", 1, 320}, 1), {E::fence, E::close});
    }
    SUBCASE("same counts but different reason") {
        Robot automatic;
        automatic.capture();
        expect(automatic.peer(w::ListenClose{"endpoint"}, 1), {E::withdraw});
        expect(automatic.peer(w::ListenClose{"timeout"}, 1), {E::fence, E::close});
    }
}

TEST_CASE("session final recognition is unique and ordered") {
    Robot r;
    r.capture();
    expect(r.peer(w::Transcript{"ok", false}), {E::transcript});
    SUBCASE("capture is still open") {
        expect(r.peer(w::Transcript{"ok", true}), {E::fence, E::close});
    }
    SUBCASE("interim after final") {
        r.send(Stop{r.tag()});
        expect(r.peer(w::Transcript{"ok", true}), {E::transcript});
        expect(r.peer(w::Transcript{"ok", false}), {E::fence, E::close});
    }
    SUBCASE("duplicate final") {
        r.send(Stop{r.tag()});
        r.peer(w::Transcript{"ok", true});
        expect(r.peer(w::Transcript{"ok", true}), {E::fence, E::close});
    }
}

TEST_CASE("session fences buffering once and waits for both cancels") {
    Robot r;
    r.buffer();
    const auto old = r.tag();
    expect(r.send(Abort{old}), {E::fence, E::cancel});
    expect(r.send(Abort{old}), {});
    expect(r.send(Start{r.tag()}), {});
    expect(r.send(Play{old, 1}), {});
    expect(r.send(Packet{1, {2}}), {});
    expect(r.peer(w::Call{}), {});
    expect(r.peer(w::Transcript{"ok", false}), {});
    expect(r.peer(w::Cue{0, "ok", {}}, 2), {});
    const auto crossed = r.peer(w::Cancel{"timeout"}, 2);
    expect(crossed, {E::cancelled});
    const auto ack = std::get<w::Cancelled>(crossed.items[0].detail);
    CHECK(ack.playback_stream == 2);
    CHECK(ack.played == 0);
    expect(r.peer(w::Cancel{"button"}, 99), {});
    r.send(Start{r.tag()});
    CHECK(r.turn.state().phase == P::waiting);
    CHECK(r.turn.state().settled == 0);
    r.peer(w::Cancelled{});
    r.capture();
    CHECK(r.tag().turn == 2);
    expect(r.send(Abort{old}), {});
    expect(r.send(Report{old, {1, 480, 0, 0, true}}), {});
    CHECK(r.turn.state().phase == P::capture);
}

TEST_CASE("session deadlines include equality and start at different edges") {
    Robot r;
    r.capture();
    r.now = 17;
    r.send(Writer{1, true});
    const auto key = r.tag();
    SUBCASE("blocked local cancel") {
        expect(r.send(Abort{key}), {E::fence});
        r.now += Turn::local_trigger_us - 1;
        expect(r.send(Abort{key}), {});
        ++r.now;
        expect(r.send(Writer{1, false}), {E::close});
    }
    SUBCASE("peer acknowledgement cannot wait behind media") {
        expect(r.peer(w::Cancel{"timeout"}), {E::fence});
        r.now += Turn::local_trigger_us - 1;
        expect(r.peer(w::Cancel{"timeout"}), {});
        ++r.now;
        expect(r.send(Tick{}), {E::close});
    }
    SUBCASE("a crossing cannot extend a pending cancel") {
        expect(r.send(Abort{key}), {E::fence});
        r.now += Turn::local_trigger_us - 1;
        expect(r.peer(w::Cancel{"button"}), {});
        ++r.now;
        expect(r.send(Writer{1, false}), {E::close});
    }
    SUBCASE("crossed and released just in time") {
        r.send(Abort{key});
        r.now += Turn::local_trigger_us - 1;
        r.peer(w::Cancel{"button"});
        expect(r.send(Writer{1, false}), {E::cancel, E::cancelled});
        r.now += 999'999;
        expect(r.send(Tick{}), {});
        CHECK(r.turn.state().online);
        ++r.now;
        expect(r.peer(w::Cancelled{}), {E::close});
    }
    SUBCASE("answer just in time") {
        r.send(Writer{1, false});
        r.send(Abort{key});
        r.now += 999'999;
        expect(r.peer(w::Cancelled{}), {});
        ++r.now;
        expect(r.send(Tick{}), {});
        CHECK(r.turn.state().online);
        r.capture();
        return;
    }
    CHECK_FALSE(r.turn.state().online);
    CHECK(r.turn.state().phase == P::idle);
}

TEST_CASE("session fences withdrawn tokens and lost generations") {
    Robot r;
    r.send(Start{r.tag()});
    const auto withdrawn = r.tag();
    r.send(Abort{withdrawn});
    r.send(Start{r.tag()});
    expect(r.send(Commit{withdrawn, true}), {});
    expect(r.send(Commit{r.tag(), true}), {E::open});
    auto stale = r.tag();
    stale.token = withdrawn.token;
    expect(r.send(Upload{stale, 7}), {});
    const auto up = r.tag();
    expect(r.send(Upload{up, 3}), {E::upload});
    r.send(Writer{1, true});
    r.send(Upload{up, 4});
    expect(r.send(Disconnected{1}), {E::fence, E::disconnect});
    r.send(Start{r.tag()});
    CHECK_FALSE(r.turn.state().online);
    r.send(Connected{1, "s1"});
    CHECK_FALSE(r.turn.state().online);
    r.send(Connected{2, "s2"});
    r.capture();
    CHECK(r.tag().turn == up.turn);
    CHECK(r.tag().stream == up.stream);
    CHECK(r.tag().token > up.token);
    expect(r.send(Abort{up}), {});
    expect(r.send(Upload{up, 1}), {});
    expect(r.send(Disconnected{1}), {});
    expect(r.send(Writer{1, true}), {});
    const w::Event old{"s1", 1, 0, w::Cancel{"timeout"}};
    expect(r.send(Peer{1, old}), {});
    expect(r.send(Upload{r.tag(), 1}), {E::upload});
    expect(r.send(Peer{2, old}), {E::fence, E::close});
}

TEST_CASE("session isolates filler callbacks and reports rendered samples") {
    Robot r;
    r.buffer("filler");
    const auto filler = r.tag();
    r.peer(w::MediaEnd{1, 480}, 2);
    r.send(Report{filler, {1, 480, 0, 0, true}});
    r.peer(w::MediaBegin{"answer"}, 4);
    expect(r.send(Play{filler, 0}), {});
    expect(r.send(Report{filler, {1, 480, 0, 0, true}}), {});
    expect(r.send(Packet{1, {4}}), {E::receive});
    expect(r.send(Play{r.tag(), 1}), {E::play});
    expect(r.peer(w::Call{}), {E::call});
    const auto progress = r.send(Report{r.tag(), {1, 100}});
    expect(progress, {E::report});
    CHECK(std::get<w::Playout>(progress.items[0].detail).played == 100);
    r.send(Rendered{r.tag(), 240});
    r.send(Rendered{filler, 480});
    expect(r.send(Report{r.tag(), {1, 101}}), {});
    CHECK(r.peer(w::Cue{239, "ok", {}}, 4).result == Result::discard);
    expect(r.peer(w::Cue{240, "ok", {}}, 4), {E::cue});
    auto out = r.peer(w::Cancel{"timeout"}, 2);
    expect(out, {E::fence, E::cancelled});
    const auto ack = std::get<w::Cancelled>(out.items[1].detail);
    CHECK(ack.playback_stream == 4);
    CHECK(ack.played == 240);
}

TEST_CASE("session burns only the legal crossed stream") {
    Robot r;
    w::Streams streams(w::Sender::device);
    constexpr auto down = w::Sender::server;
    REQUIRE(streams.reset({0, 512, 20, 20, {}, "fresh", 0}));
    r.buffer("filler");
    const auto filler = r.tag();
    REQUIRE(streams.open(down, filler.turn, filler.stream) == w::Status::accept);
    expect(r.peer(w::MediaEnd{}, 2), {E::end});
    REQUIRE(streams.end(filler.turn, filler.stream, {}) == w::Status::accept);
    const auto drain = r.send(Report{filler, {0, 0, 0, 0, true}});
    expect(drain, {E::report});
    const auto &report = drain.items[0];
    REQUIRE(streams.playout(report.tag.turn, report.tag.stream,
                            std::get<w::Playout>(report.detail)) == w::Status::accept);
    expect(r.send(Abort{r.tag()}), {E::fence, E::cancel});
    streams.fence();
    const auto crossed = r.peer(w::MediaBegin{"answer"}, 4);
    expect(crossed, {E::retire});
    CHECK(crossed.result == Result::discard);
    const auto burned = crossed.items[0].tag;
    CHECK(streams.open(down, burned.turn, burned.stream, 0, false, true) == w::Status::discard);
    CHECK(streams.high(down) == r.turn.state().playback);
    CHECK(streams.lookup(down, 4) == w::Status::discard);
    CHECK(r.turn.state().playback == 4);
    CHECK(r.send(Packet{1, {4}}).result == Result::discard);
    auto out = r.peer(w::Cancel{"timeout"}, 4);
    expect(out, {E::cancelled});
    CHECK(std::get<w::Cancelled>(out.items[0].detail).playback_stream == 2);
    expect(r.peer(w::MediaBegin{"answer"}, 6), {E::close});
}

TEST_CASE("session full writer retains the cancel lane") {
    Robot r;
    r.capture();
    r.send(Writer{1, true});
    for (unsigned i = 0; i < 10; ++i) {
        CHECK(r.send(Upload{r.tag(), i}).result == Result::queued);
    }
    SUBCASE("commit every slot before stop") {
        r.send(Stop{r.tag(), 10, 3200});
        const auto batch = r.send(Writer{1, false});
        REQUIRE(batch.size == 11);
        for (unsigned i = 0; i < 10; ++i) {
            CHECK(std::get<unsigned>(batch.items[i].detail) == i);
        }
        CHECK(batch.items[10].effect == E::stop);
    }
    SUBCASE("overflow") {
        expect(r.send(Upload{r.tag(), 10}), {E::fence, E::speech_lost});
        const auto batch = r.send(Writer{1, false});
        expect(batch, {E::retry_capture, E::cancel});
        CHECK(std::get<w::Cancel>(batch.items[1].detail).reason == "backpressure");
    }
}
TEST_CASE("session rejects old resume advice and terminal repeats") {
    Robot r;
    r.capture();
    r.send(Stop{r.tag()});
    const auto first = r.peer(w::TurnEnd{"empty", "listen"});
    expect(first, {E::complete});
    r.capture();
    r.send(Stop{r.tag()});
    const auto last = r.peer(w::TurnEnd{"empty", "listen"});
    expect(last, {E::complete});
    r.send(Start{first.items[0].tag, Origin::resume});
    CHECK(r.turn.state().phase == P::idle);
    r.send(Start{last.items[0].tag, Origin::resume});
    CHECK(r.turn.state().phase == P::queued);
    r.send(Abort{r.tag()});
    CHECK(r.peer(w::TurnEnd{"empty", "listen"}).result == Result::discard);
    r.send(Start{last.items[0].tag, Origin::resume});
    CHECK(r.turn.state().phase == P::idle);
}

TEST_CASE("session preserves FIFO behind a blocked peer answer") {
    Robot r;
    r.capture();
    r.send(Writer{1, true});
    r.peer(w::Cancel{"button"});
    r.send(Start{r.tag()});
    const auto retry = r.tag();
    expect(r.send(Commit{retry, true}), {});
    expect(r.send(Writer{1, false}), {E::cancelled});
    expect(r.send(Commit{retry, true}), {E::open});
    CHECK(r.tag().turn == 2);
    r.send(Abort{r.tag()});
    r.now = 200'000;
    r.send(Writer{1, true});
    r.peer(w::Cancel{"timeout"});
    r.now += Turn::local_trigger_us - 1;
    expect(r.send(Writer{1, false}), {E::cancelled});
    CHECK(r.turn.state().phase == P::waiting);
    expect(r.peer(w::Cancelled{}), {});
    CHECK(r.turn.state().settled == 2);
}

TEST_CASE("session rejects prior playback after reconnect and on a new turn") {
    Robot r;
    r.buffer();
    const auto old = r.tag();
    expect(r.send(Disconnected{1}), {E::fence, E::disconnect});
    r.send(Connected{2, "s2"});
    r.buffer();
    expect(r.send(Play{old, 1}), {});
    expect(r.send(Packet{1, {2}}), {});
    expect(r.send(Report{old, {1, 480}}), {});
    expect(r.send(Play{r.tag(), 1}), {E::play});
    r.peer(w::Cancel{"button"});
    r.capture();
    expect(r.peer(w::Cancel{"button"}, 2), {E::fence, E::close});
}

TEST_CASE("session scopes media gaps and rejects premature settlement") {
    Robot r;
    r.buffer();
    expect(r.send(Rejected{{2, 1, 2}, w::Status::media_gap}), {});
    r.send(Writer{1, true});
    expect(r.send(Rejected{r.tag(), w::Status::media_gap}), {E::fence});
    const auto early = r.peer(w::Cancelled{});
    expect(early, {});
    CHECK(early.result == Result::discard);
    CHECK(r.turn.state().phase == P::waiting);
    CHECK(r.turn.state().settled == 0);
    CHECK(r.turn.next_deadline() == Turn::local_trigger_us);
    const auto sent = r.send(Writer{1, false});
    expect(sent, {E::cancel});
    CHECK(std::get<w::Cancel>(sent.items[0].detail).reason == "media_gap");
    CHECK(r.turn.state().phase == P::waiting);
    CHECK(r.peer(w::Cancelled{}).result == Result::accept);
    CHECK(r.turn.state().settled == 1);
    r.send(Disconnected{1});
    r.send(Connected{2, "s2", 60});
    r.capture();
    r.send(Writer{2, true});
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(r.send(Upload{r.tag(), i}).result == Result::queued);
    }
    expect(r.send(Upload{r.tag(), 3}), {E::fence, E::speech_lost});
    expect(r.send(Writer{2, false}), {E::retry_capture, E::cancel});
}

TEST_CASE("session exposes the earliest pending trigger") {
    Robot r;
    r.capture();
    CHECK_FALSE(r.turn.next_deadline().has_value());
    r.now = 37;
    r.send(Writer{1, true});
    r.send(Abort{r.tag()});
    CHECK(r.turn.next_deadline() == 37 + Turn::local_trigger_us);
    r.now += 10'000;
    r.send(Writer{1, false});
    CHECK(r.turn.next_deadline() == 1'010'037);
    r.send(Writer{1, true});
    SUBCASE("blocked answer expires first") {
        r.now = 100'000;
        r.peer(w::Cancel{"timeout"});
        CHECK(r.turn.next_deadline() == 100'000 + Turn::local_trigger_us);
        r.send(Writer{1, false});
        CHECK(r.turn.next_deadline() == 1'010'037);
        r.peer(w::Cancelled{});
        CHECK_FALSE(r.turn.next_deadline().has_value());
    }
    SUBCASE("outstanding cancel expires first") {
        r.now = 960'000;
        r.peer(w::Cancel{"timeout"});
        CHECK(r.turn.next_deadline() == 1'010'037);
        r.now = 1'010'037;
        expect(r.send(Tick{}), {E::close});
    }
    SUBCASE("the trigger cannot wrap") {
        r.peer(w::Cancelled{});
        r.send(Writer{1, false});
        r.capture();
        r.now = std::numeric_limits<w::Clock>::max() - 1;
        r.send(Abort{r.tag()});
        CHECK(r.turn.next_deadline() == std::numeric_limits<w::Clock>::max());
        ++r.now;
        expect(r.send(Tick{}), {E::close});
    }
}

TEST_CASE("session calls keep their original scope") {
    Robot r;
    const w::Call call{"op", "status", {"{}"}, 100};
    const w::Event unbound{"s1", 0, 0, call};
    const w::Event first{"s1", 1, 0, call};
    const auto session_call = [&] {
        const auto out = r.send(Peer{1, unbound});
        expect(out, {E::call});
        CHECK(out.items[0].tag.generation == 1);
        CHECK(out.items[0].tag.turn == 0);
        CHECK(out.items[0].tag.stream == 0);
    };
    session_call();
    r.capture();
    session_call();
    const auto active = r.send(Peer{1, first});
    expect(active, {E::call});
    CHECK(active.items[0].tag.turn == 1);
    r.send(Abort{r.tag()});
    session_call();
    CHECK(r.send(Peer{1, first}).result == Result::discard);
    CHECK(r.turn.state().phase == P::waiting);
    r.peer(w::Cancelled{});
    r.capture();
    const auto retired = r.send(Peer{1, first});
    expect(retired, {});
    CHECK(retired.result == Result::discard);
    const w::Event future{"s1", 3, 0, call};
    expect(r.send(Peer{1, future}), {E::fence, E::close});
}

TEST_CASE("session job correlations survive retirement") {
    for (const w::Body &body :
         {w::Body{w::Job{"j", "running", 1, 10, {}}}, w::Body{w::JobAck{"j", 1}}}) {
        Robot r;
        const auto accept = [&](unsigned turn) {
            const auto before = r.tag();
            const auto phase = r.turn.state().phase;
            const w::Event event{"s1", turn, 0, body};
            const auto out = r.send(Peer{1, event});
            expect(out, {});
            CHECK(out.result == Result::accept);
            CHECK(r.turn.state().phase == phase);
            CHECK(r.tag().turn == before.turn);
            CHECK(r.tag().stream == before.stream);
        };
        accept(0);
        r.capture();
        accept(0);
        accept(1);
        r.send(Abort{r.tag()});
        accept(1);
        r.peer(w::Cancelled{});
        r.capture();
        accept(1);
        const w::Event future{"s1", 3, 0, body};
        expect(r.send(Peer{1, future}), {E::fence, E::close});
    }
}

TEST_CASE("session errors enforce severity and stream ownership") {
    Robot r;
    r.capture();
    const w::Error info{"busy", false, {}};
    const w::Event session{"s1", 0, 0, info};
    const w::Event invalid{"s1", 0, 1, info};
    const auto notice = r.send(Peer{1, session});
    expect(notice, {});
    CHECK(notice.result == Result::accept);
    const auto owned = r.peer(info, 1);
    expect(owned, {});
    CHECK(owned.result == Result::accept);
    CHECK(r.turn.state().phase == P::capture);
    SUBCASE("fatal ends the session") {
        expect(r.peer(w::Error{"invalid_control", true, {}}), {E::fence, E::disconnect});
        CHECK_FALSE(r.turn.state().online);
    }
    SUBCASE("stream without turn") {
        const auto out = r.send(Peer{1, invalid});
        expect(out, {E::fence, E::close});
        CHECK(std::get<w::Count>(out.items[1].detail) == 1002);
    }
    SUBCASE("unused stream") {
        const auto out = r.peer(info, 2);
        expect(out, {E::fence, E::close});
        CHECK(std::get<w::Count>(out.items[1].detail) == 1002);
    }
    SUBCASE("retired") {
        r.send(Abort{r.tag()});
        const auto out = r.peer(info, 1);
        expect(out, {});
        CHECK(out.result == Result::discard);
        CHECK(r.turn.state().phase == P::waiting);
    }
}

TEST_CASE("session discards repeated media end while draining") {
    Robot r;
    r.buffer();
    w::Streams streams(w::Sender::device);
    constexpr auto down = w::Sender::server;
    REQUIRE(streams.reset({0, 512, 20, 20, {}, "fresh", 0}));
    REQUIRE(streams.open(down, 1, 2) == w::Status::accept);
    w::HeaderBytes header;
    REQUIRE(w::write_header({2}, header));
    const std::string bytes(reinterpret_cast<const char *>(header.data()), header.size());
    w::Frame frame;
    REQUIRE(streams.packet(down, bytes + "H", frame) == w::Status::accept);
    expect(r.send(Packet{1, frame.header}), {E::receive});

    const w::MediaEnd end{1, 480};
    REQUIRE(streams.end(1, 2, end) == w::Status::accept);
    expect(r.peer(end, 2), {E::end});
    SUBCASE("wire repeat during drain") {
        const auto status = streams.end(1, 2, end);
        REQUIRE(status == w::Status::discard);
        const auto repeat = r.send(Rejected{r.tag(), status});
        CHECK(repeat.result == Result::discard);
        expect(repeat, {});
        REQUIRE(r.turn.state().phase == P::draining);
        const w::Playout drained{1, 480, 0, 0, true};
        expect(r.send(Report{r.tag(), drained}), {E::report});
        CHECK(streams.playout(1, 2, drained) == w::Status::accept);
        expect(r.peer(w::TurnEnd{"ok", "idle"}), {E::complete});
    }
    SUBCASE("second accepted lifecycle end during drain") {
        const auto invalid = r.peer(end, 2);
        expect(invalid, {E::fence, E::close});
        CHECK(std::get<w::Count>(invalid.items[1].detail) == 1002);
    }
}
