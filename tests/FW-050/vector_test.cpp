#include "model/release.hpp"
#include "model/turn.hpp"

#include <fstream>
#include <map>
#include <string>

using namespace harness;

TEST_CASE("release follows every pinned server crash boundary") {
    using U = Update;
    const std::map<std::string, U> events{{"offer", U::offer},
                                          {"download", U::download},
                                          {"finish", U::finish},
                                          {"stall", U::stall},
                                          {"artifact-error", U::artifact_error},
                                          {"withdraw", U::withdraw},
                                          {"replace", U::replace},
                                          {"reset", U::reset},
                                          {"boot-candidate", U::boot_candidate},
                                          {"boot-previous", U::boot_previous},
                                          {"mark-valid", U::mark_valid},
                                          {"select", U::select},
                                          {"fail", U::fail},
                                          {"server-down", U::server_down},
                                          {"healthy", U::healthy},
                                          {"timeout", U::timeout}};
    constexpr const char *phases[] = {"idle",     "offered",  "downloading",
                                      "verified", "selected", "pending-boot"};
    constexpr const char *outcomes[] = {"none", "confirmed", "rolled-back", "failed"};
    const std::map<std::string, CheckResult> checks{{"good", CheckResult::good},
                                                    {"bad", CheckResult::bad},
                                                    {"incompatible", CheckResult::incompatible},
                                                    {"installed", CheckResult::installed}};
    std::string check;
    std::ifstream input(RELEASE_VECTORS);
    std::string name, previous, action, phase, outcome;
    unsigned selection = 0, elapsed = 0, running = 0, selected = 0, count = 0;
    int last = 0, attempts = 0;
    Release ota;
    Port port;
    while (input >> name >> action >> check >> selection >> elapsed >> phase >> running >>
           selected >> last >> attempts >> outcome) {
        CAPTURE(name);
        CAPTURE(action);
        ++count;
        if (previous != name) {
            ota = {};
            previous = name;
        }
        const auto s = ota.step({events.at(action), selection, elapsed, checks.at(check)}, port);
        REQUIRE(s.invariant());
        CHECK(phase == phases[static_cast<unsigned>(s.phase)]);
        CHECK(running == s.running);
        CHECK(selected == s.selected);
        if (last != -2) {
            CHECK(s.last == last);
        }
        if (attempts != -1) {
            CHECK(s.attempts == static_cast<unsigned>(attempts));
        }
        if (outcome != "-") {
            CHECK(outcome == outcomes[static_cast<unsigned>(s.outcome)]);
        }
    }
    CHECK(count == 114);
}

namespace {
struct WireStep {
    std::string name, action, result, reply;
    unsigned sid = 0, turn = 0, stream = 0, played = 0, code = 0, reply_turn = 0, reply_stream = 0,
             reply_played = 0;
    unsigned initial_turn = 0, up = 0, down = 0;
    bool read(std::istream &in) {
        return bool(in >> name >> initial_turn >> up >> down >> action >> sid >> turn >> stream >>
                    played >> result >> code >> reply >> reply_turn >> reply_stream >>
                    reply_played);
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
            static const std::map<std::string, Effect> sent{{"greeting", Effect::greeting},
                                                            {"commit", Effect::open},
                                                            {"close_input", Effect::listen_close},
                                                            {"abort", Effect::cancel},
                                                            {"callback", Effect::upload},
                                                            {"progress", Effect::progress},
                                                            {"drain", Effect::playout}};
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
} // namespace

TEST_CASE("device fencing vectors check disposition close code and committed output") {
    using A = Action;
    const std::map<std::string, A> actions{{"greeting", A::greeting},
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
    std::ifstream input(FENCING_VECTORS);
    Turn model;
    WireStep row;
    std::string previous, role;
    unsigned steps = 0, cases = 0;
    bool fenced = false;
    while (row.read(input)) {
        REQUIRE(bool(input >> role));
        CAPTURE(row.name);
        CAPTURE(row.action);
        if (row.name != previous) {
            ++cases;
            fenced = false;
            model = {};
            previous = row.name;
            if (row.initial_turn) {
                model.state = {Phase::thinking, row.initial_turn, row.down, (row.up + 1) / 2, 1,
                               row.up};
            }
        }
        ++steps;
        Port port;
        const auto a = actions.at(row.action);
        if (a == A::commit) {
            model.step({A::start}, port);
        }
        const auto state =
            model.step({a, row.sid, row.turn, row.stream, model.state.token,
                        role == "greeting" ? Kind::greeting : Kind::answer, row.played},
                       port);
        CHECK(state.invariant());
        CHECK(model.result == results.at(row.result));
        CHECK(port.attempts() == row.expected(fenced));
        if (a == A::abort || a == A::peer_cancel) {
            fenced = true;
        }
        if (row.result == "discard" && (a == A::answer || a == A::filler)) {
            CHECK(state.playback == row.stream);
        }
        if (row.result == "close") {
            CHECK(state.phase == Phase::closed);
        }
    }
    CHECK(cases == 13);
    CHECK(steps == 81);
}
