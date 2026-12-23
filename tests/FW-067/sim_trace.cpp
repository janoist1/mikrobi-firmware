#include "FW-062/sim.hpp"
#include "traces.hpp"

namespace mikrobi::test {

Traces told_by_sim(Story story) {
    VirtualSim sim{{}};
    auto &link = sim.robot->link();
    REQUIRE(sim.online());
    sim.run(500);
    REQUIRE(link.talk());
    if (story == Story::loss) {
        REQUIRE(sim.reaches(session::Phase::capture));
        sim.run(200);
        REQUIRE(link.drop());
        REQUIRE(sim.online());
    } else {
        REQUIRE(sim.reaches(session::Phase::playing));
        if (story == Story::abort) {
            sim.run(200);
            REQUIRE(link.talk());
        }
        REQUIRE(sim.reaches(session::Phase::idle));
    }
    return {sim.decisions(), sim.server.trace};
}

} // namespace mikrobi::test
