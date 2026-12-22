#include "model/release.hpp"
#include "model/replay.hpp"
#include "subjects.hpp"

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

TEST_CASE(
    "device vectors check Turn verdicts close numbers and effects on all three implementations") {
    replay_turns<Turn>(TURN_VECTORS);
    replay_turns<TurnDevice>(TURN_VECTORS);
    replay_turns<LedgerTurn>(TURN_VECTORS);
}

TEST_CASE("device vectors check Resume confirmation on all three implementations") {
    replay_resume<Resume>(RESUME_VECTORS);
    replay_resume<ResumeDevice>(RESUME_VECTORS);
    replay_resume<ComposedDevice>(RESUME_VECTORS);
}
