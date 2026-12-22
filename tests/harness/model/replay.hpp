#ifndef MIKROBI_HARNESS_MODEL_REPLAY_HPP
#define MIKROBI_HARNESS_MODEL_REPLAY_HPP

#include "resume.hpp"
#include "turn.hpp"

#include <fstream>
#include <map>
#include <string>

namespace harness {
namespace replay_detail {
struct WireStep {
    std::string name, phase, action, result, reply, role, outcome, next;
    bool expressions = false, identifier = false;
    unsigned sid = 0, turn = 0, stream = 0, played = 0, code = 0, reply_turn = 0, reply_stream = 0,
             reply_played = 0;
    unsigned initial_turn = 0, up = 0, down = 0;
    bool read(std::istream &in) {
        return bool(in >> name >> phase >> initial_turn >> up >> down >> action >> sid >> turn >>
                    stream >> played >> result >> code >> reply >> reply_turn >> reply_stream >>
                    reply_played >> role >> outcome >> next >> expressions >> identifier);
    }

    std::vector<Attempt> expected(bool fenced) const {
        std::vector<Attempt> trace;
        if (!fenced && (action == "abort" || action == "peer_cancel" || code)) {
            trace.push_back({Effect::fence, initial_turn ? initial_turn : turn});
        }
        if (code) {
            trace.push_back({Effect::close, code});
        }
        if (result == "sent") {
            static const std::map<std::string, Effect> sent{
                {"greeting", Effect::greeting}, {"notify", Effect::notify},
                {"commit", Effect::open},       {"close_input", Effect::listen_close},
                {"abort", Effect::cancel},      {"callback", Effect::upload},
                {"progress", Effect::progress}, {"drain", Effect::playout}};
            trace.push_back({sent.at(action), turn, stream, played});
        }
        if (action == "packet" && result == "accept") {
            trace.push_back({Effect::receive, turn, stream});
        }
        if (reply != "-") {
            REQUIRE((reply == "cancel" || reply == "cancelled"));
            trace.push_back({reply == "cancel" ? Effect::cancel : Effect::cancelled, reply_turn,
                             reply_stream, reply_played});
        }
        return trace;
    }
};

// Reach the pinned precondition using ordinary device operations so that
// adapters need no setter for the oracle's private state.
template <class Device> TurnState prepare(Device &device, const WireStep &row) {
    using A = Action;
    Port ignored;
    TurnState state;
    auto apply = [&](Input e) { state = device.step(e, ignored); };
    for (unsigned n = 1; n <= row.initial_turn; ++n) {
        const bool capture = n == row.initial_turn ? row.up != 0 : row.up == 3;
        const Kind role = capture ? Kind::answer : Kind::greeting;
        if (capture) {
            apply({A::start});
            apply({A::commit});
            if (row.phase == "capture") {
                break;
            }
            apply({A::close_input});
        } else {
            apply({A::greeting});
        }
        if (n == row.initial_turn && row.phase == "thinking") {
            break;
        }
        apply({A::reply, 1, n, 0, 0, role});
        if (n == row.initial_turn && row.phase == "reply") {
            break;
        }
        apply({A::answer, 1, n, 2, 0, role});
        if (row.phase == "playing") {
            break;
        }
        apply({A::end_media, 1, n, 2});
        if (row.phase == "draining") {
            break;
        }
        apply({A::drain});
        apply({A::finish, 1, n});
    }
    const std::map<std::string, Phase> phases{
        {"idle", Phase::idle},         {"capture", Phase::capture},   {"playing", Phase::playing},
        {"draining", Phase::draining}, {"thinking", Phase::thinking}, {"reply", Phase::reply}};
    REQUIRE(state.phase == phases.at(row.phase));
    REQUIRE(state.turn == row.initial_turn);
    REQUIRE(state.playback == row.down);
    REQUIRE(state.upload == row.up);
    return state;
}

} // namespace replay_detail

template <class Device> void replay_turns(const char *path) {
    using A = Action;
    const std::map<std::string, A> actions{{"notify", A::notify},
                                           {"cue", A::cue},
                                           {"goodbye", A::goodbye},
                                           {"greeting", A::greeting},
                                           {"commit", A::commit},
                                           {"close_input", A::close_input},
                                           {"peer_close", A::peer_close},
                                           {"reply", A::reply},
                                           {"answer", A::answer},
                                           {"filler", A::filler},
                                           {"end_media", A::end_media},
                                           {"finish", A::finish},
                                           {"drain", A::drain},
                                           {"progress", A::progress},
                                           {"abort", A::abort},
                                           {"peer_cancel", A::peer_cancel},
                                           {"ack", A::ack},
                                           {"call", A::call},
                                           {"callback", A::callback},
                                           {"packet", A::packet},
                                           {"block", A::block},
                                           {"unblock", A::unblock}};
    const std::map<std::string, Turn::Result> results{
        {"sent", Turn::Result::accept},   {"queued", Turn::Result::queued},
        {"accept", Turn::Result::accept}, {"discard", Turn::Result::discard},
        {"close", Turn::Result::close},   {"committed", Turn::Result::accept}};
    const std::map<std::string, End> ends{{"ok", End::ok},
                                          {"failed", End::failed},
                                          {"empty", End::empty},
                                          {"busy", End::busy},
                                          {"expired", End::expired}};
    const std::map<std::string, Kind> kinds{{"answer", Kind::answer}, {"departure", Kind::notice},
                                            {"notice", Kind::notice}, {"greeting", Kind::greeting},
                                            {"story", Kind::story},   {"filler", Kind::answer},
                                            {"-", Kind::answer}};
    const std::map<std::string, Next> hints{
        {"idle", Next::idle}, {"sleep", Next::sleep}, {"listen", Next::listen}};
    std::ifstream input(path);
    Device device;
    TurnState state;
    replay_detail::WireStep row;
    std::string previous;
    unsigned steps = 0, cases = 0;
    bool fenced = false;
    while (row.read(input)) {
        CAPTURE(row.name);
        CAPTURE(row.action);
        if (row.name != previous) {
            ++cases;
            previous = row.name;
            device = {};
            state = replay_detail::prepare(device, row);
            fenced = false;
        }
        ++steps;
        Port port;
        const auto a = actions.at(row.action);
        if (a == A::commit) {
            state = device.step({A::start}, port);
            fenced = false;
        }
        Input event{a,
                    row.sid,
                    row.turn,
                    row.stream,
                    state.token,
                    kinds.at(row.role),
                    row.played,
                    ends.at(row.outcome),
                    hints.at(row.next),
                    row.expressions,
                    row.identifier};
        state = device.step(event, port);
        CHECK(state.invariant());
        CHECK(device.result == results.at(row.result));
        CHECK(port.attempts() == row.expected(fenced));
        if (a == A::abort || a == A::peer_cancel || a == A::finish) {
            fenced = true;
        }
        if (row.result == "discard" && (a == A::answer || a == A::filler)) {
            CHECK(state.playback == row.stream);
        }
        if (row.code || a == A::goodbye) {
            CHECK(state.phase == Phase::closed);
        }
    }
    CHECK(cases == 64);
    CHECK(steps == 283);
}

template <class Device> void replay_resume(const char *path) {
    std::ifstream input(path);
    std::string name, context, result, selected;
    HelloAck ack;
    unsigned code = 0, count = 0;
    const std::map<std::string, Context> contexts{
        {"fresh", Context::fresh}, {"expired", Context::expired}, {"context", Context::resumed}};
    while (input >> name >> ack.offered >> ack.sid >> ack.selected >> context >> result >> code >>
           selected) {
        ++count;
        CAPTURE(name);
        Device device;
        Port setup, port;
        REQUIRE(device.step(Link::connect, setup).phase == Connection::negotiating);
        ack.context = contexts.at(context);
        const auto state = device.step(ack, port);
        CHECK(state.invariant());
        if (result == "close") {
            CHECK(state.phase == Connection::closed);
            CHECK(port.attempts() == std::vector<Attempt>{{Effect::close, code}});
        } else {
            REQUIRE(result == "accept");
            CHECK(state.phase == Connection::ready);
            CHECK(state.sid == ack.sid);
            CHECK(state.context == contexts.at(selected));
            CHECK(port.attempts().empty());
        }
    }
    CHECK(count == 6);
}

} // namespace harness
#endif
