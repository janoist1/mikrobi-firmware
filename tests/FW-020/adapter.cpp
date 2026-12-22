#include "model/replay.hpp"
#include "synchronous.hpp"

namespace {
namespace h = harness;
namespace s = mikrobi::session;
namespace w = mikrobi::wire;
using A = h::Action;
using E = s::Effect;
using F = h::Effect;

h::Phase phase(const s::State &state) {
    using P = h::Phase;
    // The oracle's playing includes pre-roll buffering.
    constexpr P map[] = {P::idle,  P::queued,  P::reserved, P::capture,  P::thinking,
                         P::reply, P::playing, P::playing,  P::draining, P::waiting};
    return state.online ? map[static_cast<unsigned>(state.phase)] : P::closed;
}

void observe(const s::Action &action, h::Port &port) {
    const auto t = action.tag.turn, id = action.tag.stream;
    switch (action.effect) {
    case E::reserve:
        return port({F::reserve, t});
    case E::greeting:
        return port({F::greeting, t});
    case E::notice:
        return port({F::notify, t});
    case E::open:
        return port({F::open, t, id});
    case E::upload:
        return port({F::upload, t, id});
    case E::stop:
        return port({F::listen_close, t, id});
    case E::play:
        return port({F::play, t, id});
    case E::receive:
        return port({F::receive, t, id});
    case E::call:
        return port({F::tool, t});
    case E::fence:
        return port({F::fence, t});
    case E::speech_lost:
    case E::retry_capture:
        FAIL("upload overflow outside the projected writer scenarios");
        return;
    case E::cancel:
        return port({F::cancel, t});
    case E::cancelled: {
        const auto ack = std::get<w::Cancelled>(action.detail);
        return port({F::cancelled, t, ack.playback_stream, ack.played});
    }
    case E::report: {
        const auto report = std::get<w::Playout>(action.detail);
        return port({report.drained ? F::playout : F::progress, t, id, report.played});
    }
    case E::close:
        return port({F::close, std::get<w::Count>(action.detail)});
    // Local bookkeeping and UI effects have no harness Attempt.
    case E::cue:
    case E::begin:
    case E::end:
    case E::retire:
    case E::complete:
    case E::disconnect:
    case E::withdraw:
    case E::hint:
    case E::transcript:
        return;
    }
}

w::Body body(const h::Input &e) {
    constexpr w::Text kinds[]{"answer", "greeting", "notice", "story"};
    constexpr w::Text outcomes[]{"failed", "ok", "busy", "empty", "expired"};
    constexpr w::Text next[]{"idle", "listen", "sleep"};
    const auto role = kinds[static_cast<unsigned>(e.kind)];
    switch (e.action) {
    case A::reply:
        return w::ReplyBegin{role};
    case A::answer:
        return w::MediaBegin{role};
    case A::filler:
        return w::MediaBegin{"filler"};
    case A::end_media:
        return w::MediaEnd{};
    case A::peer_close:
        return w::ListenClose{"endpoint"};
    case A::peer_cancel:
        return w::Cancel{"timeout"};
    case A::ack:
        return w::Cancelled{e.stream, e.played};
    case A::call:
        return w::Call{};
    case A::cue:
        return w::Cue{e.played, e.identifier ? "neutral" : "!", {}};
    case A::goodbye:
        return w::Goodbye{"shutdown"};
    case A::finish:
        return w::TurnEnd{outcomes[static_cast<unsigned>(e.end)],
                          next[static_cast<unsigned>(e.next)]};
    default:
        FAIL("missing event mapping");
        return {};
    }
}

struct Adapter {
    h::Turn::Result result{};
    inline static session_test::Speaker speaker;
    s::Turn device{speaker};
    w::Clock now{};
    Adapter() { device.step(0, s::Connected{1, "s1"}); }

    s::Actions control(const h::Input &e) {
        const auto generation = device.state().generation;
        w::Event event{e.sid == generation ? "s1" : "foreign", e.turn, e.stream, body(e)};
        if (e.action == A::cue) {
            // FW-050 projects the capability and identifier separately.
            w::Names caps;
            caps.size = e.expressions ? 1 : 0;
            caps.items[0] = "expressions";
            w::Codec codec;
            std::array<char, 512> bytes{};
            std::size_t written{};
            const auto status = codec.encode(w::Sender::server, {{}, "s1", &caps}, event,
                                             bytes.data(), bytes.size(), written);
            if (status != w::Status::accept) {
                return device.step(now, s::Rejected{device.tag(), status});
            }
        }
        return device.step(now, s::Peer{generation, event});
    }

    s::Actions apply(const h::Input &e) {
        const auto gen = device.state().generation;
        const auto tag = device.tag();
        switch (e.action) {
        case A::start:
            return device.step(now, s::Start{device.tag()});
        case A::commit:
            return device.step(now, s::Commit{tag, true});
        case A::reserve:
        case A::greeting:
            return device.step(
                now, s::Wake{device.tag(), s::Detector::model_a, e.action == A::greeting});
        case A::notify:
            return device.step(now, s::Notice{device.tag()});
        case A::close_input:
            return device.step(now, s::Stop{tag});
        case A::abort:
            return device.step(now, s::Abort{tag});
        case A::callback: {
            const s::Tag saved{e.sid, e.turn, e.stream, e.token};
            if (e.stream % 2) {
                return device.step(now, s::Upload{saved, 0});
            }
            return device.step(now, s::Play{saved, 0});
        }
        case A::drain:
        case A::progress:
            return device.step(now, s::Report{tag, {0, e.played, 0, 0, e.action == A::drain}});
        case A::packet:
            return device.step(now, s::Packet{gen, {e.stream}});
        case A::block:
        case A::unblock:
            return device.step(now, s::Writer{gen, e.action == A::block});
        case A::reconnect:
            return device.step(now, s::Connected{gen + 1, "s1"});
        case A::pump:
            return device.step(now, s::Tick{});
        default:
            return control(e);
        }
    }

    h::TurnState step(const h::Input &e, h::Port &port) {
        const auto &v = device.state();
        auto deliver = [&](const s::Actions &batch) {
            for (std::size_t i = 0; i < batch.size; ++i) {
                observe(batch.items[i], port);
            }
            session_test::complete(device, now, batch);
            constexpr h::Turn::Result results[]{h::Turn::Result::accept, h::Turn::Result::discard,
                                                h::Turn::Result::queued, h::Turn::Result::close,
                                                h::Turn::Result::accept};
            result = results[static_cast<unsigned>(batch.result)];
        };
        if (e.action == A::blocked_abort && v.phase != s::Phase::waiting &&
            v.phase != s::Phase::idle) {
            deliver(device.step(now, s::Writer{v.generation, true}));
            deliver(device.step(now, s::Abort{device.tag()}));
            now += s::Turn::local_limit_us;
            deliver(device.step(now, s::Writer{v.generation, false}));
        } else if (e.action == A::timeout || e.action == A::blocked_abort) {
            if (e.action == A::timeout) {
                now += s::Turn::ack_limit_us;
            }
            deliver(device.step(now, s::Tick{}));
        } else {
            deliver(apply(e));
        }
        return {phase(v),
                v.turn,
                v.playback,
                static_cast<unsigned>(v.token),
                static_cast<unsigned>(v.generation),
                v.upload};
    }
};

} // namespace

TEST_CASE("session agrees with the seeded turn oracle") {
    for (unsigned seed = 0; seed < 200; ++seed) {
        h::run_model<h::Turn, Adapter>(seed, 200);
    }
}

TEST_CASE("session replays every projected turn vector") { h::replay_turns<Adapter>(TURN_VECTORS); }

namespace {
struct Row {
    std::string name, from, type, mode, reason, outcome, next, result;
    unsigned turn{}, stream{}, packets{}, samples{}, code{};
    bool final{}, text{};
    bool read(std::istream &in) {
        return bool(in >> name >> from >> type >> turn >> stream >> mode >> reason >> packets >>
                    samples >> final >> text >> outcome >> next >> result >> code);
    }
    s::Actions run(s::Turn &device) const {
        if (from == "D") {
            if (type == "listen_open") {
                device.step(0, s::Start{device.tag()});
                return device.step(0, s::Commit{device.tag(), true, mode == "manual"});
            }
            if (type == "upload") {
                return device.step(0, s::Upload{device.tag(), 0});
            }
            REQUIRE(type == "listen_close");
            return device.step(0, s::Stop{device.tag(), packets, samples});
        }
        w::Event event{"s1", turn, stream, {}};
        if (type == "listen_close") {
            event.body = w::ListenClose{reason, packets, samples};
        } else if (type == "transcript") {
            event.body = w::Transcript{text ? "ok" : "", final};
        } else {
            REQUIRE(type == "turn_end");
            event.body = w::TurnEnd{outcome, next};
        }
        return device.step(0, s::Peer{1, event});
    }
};

} // namespace

TEST_CASE("session replays manual and recognition vectors") {
    std::ifstream in(RECOGNITION_VECTORS);
    Row row;
    std::string previous;
    session_test::Speaker speaker;
    s::Turn device{speaker};
    unsigned cases = 0, steps = 0;
    while (row.read(in)) {
        CAPTURE(row.name);
        if (previous != row.name) {
            ++cases;
            previous = row.name;
            device = s::Turn{speaker};
            device.step(0, s::Connected{1, "s1"});
        }
        ++steps;
        const auto out = row.run(device);
        if (row.result == "close") {
            REQUIRE(out.result == s::Result::close);
            REQUIRE(out.size == 2);
            CHECK(out.items[0].effect == E::fence);
            CHECK(std::get<w::Count>(out.items[1].detail) == row.code);
        } else {
            CHECK(out.result == s::Result::accept);
            REQUIRE(out.size == 1);
            const auto &a = out.items[0];
            CHECK(a.tag.turn == row.turn);
            CHECK(a.tag.stream == row.stream);
            CHECK(a.effect == (row.type == "listen_open"    ? E::open
                               : row.type == "upload"       ? E::upload
                               : row.type == "listen_close" ? E::stop
                                                            : E::transcript));
        }
    }
    CHECK(cases == 4);
    CHECK(steps == 14);
}
