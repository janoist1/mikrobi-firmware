#include "model/release.hpp"

#include <fstream>
#include <map>
#include <string>

using namespace harness;

TEST_CASE("release follows every pinned server crash boundary") {
    using U = Update;
    const std::map<std::string, U> events{{"offer", U::offer},
                                          {"incompatible", U::incompatible},
                                          {"installed", U::installed},
                                          {"download", U::download},
                                          {"verified", U::verified},
                                          {"bad", U::bad},
                                          {"stall", U::bad},
                                          {"artifact-error", U::bad},
                                          {"withdraw", U::withdraw},
                                          {"replace", U::withdraw},
                                          {"reset", U::reset},
                                          {"boot-candidate", U::reset},
                                          {"boot-previous", U::previous},
                                          {"mark-valid", U::mark_valid},
                                          {"select", U::select},
                                          {"fail", U::failure},
                                          {"server-down", U::offline},
                                          {"healthy", U::healthy},
                                          {"timeout", U::timeout}};
    constexpr const char *phases[] = {"idle",     "offered",  "downloading",
                                      "verified", "selected", "pending-boot"};
    constexpr const char *outcomes[] = {"none", "confirmed", "rolled-back", "failed"};
    std::ifstream input(RELEASE_VECTORS);
    std::string name, previous, action, phase, outcome;
    unsigned selection = 0, elapsed = 0, running = 0, selected = 0, count = 0;
    int last = 0, attempts = 0;
    Release ota;
    Port port;
    while (input >> name >> action >> selection >> elapsed >> phase >> running >> selected >>
           last >> attempts >> outcome) {
        CAPTURE(name);
        CAPTURE(action);
        ++count;
        if (previous != name) {
            ota = {};
            previous = name;
        }
        const auto s = ota.step({events.at(action), selection, elapsed}, port);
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
