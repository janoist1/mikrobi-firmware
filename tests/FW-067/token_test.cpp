#include "board_robot.hpp"

// A server that refuses the token, and gets repaired some day.
namespace {
using namespace mikrobi;
using namespace mikrobi::test;
using app::Expression;
using session::Phase;
using Greeting = Plan::Greeting;
constexpr std::uint64_t pause_ms = app::Link::refused_retry_us / 1000;

Plan refusing(std::string status = "401 Unauthorized") {
    Plan plan;
    plan.greeting = Greeting::no_upgrade;
    plan.refusal = std::move(status);
    return plan;
}
bool refused(BoardRobot &robot) {
    return robot.until([&robot] { return robot.talk->link().denied(); }, 1000);
}
} // namespace

TEST_CASE("a repaired server gets its robot back without anybody's help") {
    BoardRobot robot{refusing()};
    REQUIRE(refused(robot));
    const auto faces = robot.faces.size();
    CHECK(robot.network.connects == 1);
    robot.rest(pause_ms - 10'000);
    robot.press(); // It is answered, but it hurries nothing.
    robot.run(500);
    CHECK(robot.network.connects == 1);
    CHECK(robot.shared.notice == cues::Notice::refused);
    robot.run(5000);
    CHECK(robot.shared.notice == cues::Notice::none);
    robot.network.down_us = 200'000;
    REQUIRE(robot.until([&robot] { return robot.network.connects == 2; }, 6000));
    robot.run(100);
    robot.press(); // In the middle of the attempt.
    robot.run(10);
    CHECK(robot.shared.notice == cues::Notice::refused);
    robot.run(1000);
    robot.network.down_us = 0;
    CHECK(robot.network.connects == 2);
    CHECK(robot.faces.size() == faces); // The attempt does not show.
    robot.server.plan.greeting = Greeting::accept;
    robot.rest(pause_ms - 2000);
    CHECK_FALSE(robot.talk->link().online());
    REQUIRE(robot.online());
    CHECK_FALSE(robot.talk->link().denied());
    CHECK(robot.network.connects == 3);
    robot.run(500);
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    CHECK(robot.server.violations.empty());
}

TEST_CASE("a token that is refused in the middle of a reply is tried again later") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    robot.server.plan.greeting = Greeting::no_upgrade;
    robot.server.plan.refusal = "403 Forbidden";
    robot.network.lose();
    REQUIRE(robot.until([&robot] { return robot.talk->link().denied(); }));
    CHECK(robot.network.connects == 2);
    CHECK(robot.talk->link().state().phase == Phase::idle);
    robot.server.plan.greeting = Greeting::accept;
    robot.rest(pause_ms - 1000);
    CHECK(robot.network.connects == 2);
    REQUIRE(robot.online());
    CHECK(robot.network.connects == 3);
}

// Each pause of five minutes costs a sanitizer about 15 s, and a test has 60 s.
void refuses_again(BoardRobot &robot, const char *status, bool trusted) {
    const auto before = robot.network.connects;
    robot.server.plan.refusal = status;
    robot.network.untrusted = !trusted;
    robot.rest(pause_ms - 1000);
    CHECK(robot.network.connects == before);
    robot.run(1500);
    CHECK(robot.network.connects == before + 1);
    CHECK(robot.talk->link().denied());
}

TEST_CASE("every refusal of the server keeps the slow pace") {
    BoardRobot robot{refusing("404 Not Found")};
    REQUIRE(refused(robot));
    refuses_again(robot, "409 Conflict", true);
    robot.server.plan.greeting = Greeting::accept;
    robot.rest(pause_ms - 1000);
    REQUIRE(robot.online());
    CHECK(robot.network.connects == 3);
}

TEST_CASE("a certificate that is refused keeps the slow pace") {
    BoardRobot robot{refusing("404 Not Found")};
    REQUIRE(refused(robot));
    refuses_again(robot, "401 Unauthorized", false);
    refuses_again(robot, "404 Not Found", true);
}

void waits_for_a_new_way(BoardRobot &robot) {
    const auto connects = robot.network.connects;
    robot.rest(pause_ms + 1000);
    CHECK(robot.network.connects == connects); // Another client may have taken over.
    CHECK(robot.talk->link().denied());
}

TEST_CASE("a session that the server closes for policy waits for a new way") {
    BoardRobot robot{refusing()};
    robot.server.plan.greeting = Greeting::policy;
    REQUIRE(refused(robot));
    CHECK(robot.network.connects == 1);
    waits_for_a_new_way(robot);
}

TEST_CASE("a session closed for policy waits for a new way also after a refusal") {
    BoardRobot robot{refusing()};
    REQUIRE(refused(robot));
    robot.server.plan.greeting = Greeting::policy;
    robot.rest(pause_ms + 1000);
    CHECK(robot.network.connects == 2);
    waits_for_a_new_way(robot);
}

TEST_CASE("a server that is gone at the next attempt is no longer one that refuses") {
    BoardRobot robot{refusing()};
    REQUIRE(refused(robot));
    robot.network.refuse = true;
    robot.rest(pause_ms - 1000);
    REQUIRE(robot.until([&robot] { return !robot.talk->link().denied(); }, 1100));
    robot.press();
    robot.run(100);
    CHECK(robot.shared.notice == cues::Notice::no_server);
    robot.run(20'000); // The client asks at its own pace for a lost server.
    CHECK(robot.network.connects > 3);
    robot.network.refuse = false;
    REQUIRE(robot.until([&robot] { return robot.talk->link().denied(); }, 40'000));
    const auto connects = robot.network.connects;
    robot.rest(pause_ms - 1000);
    CHECK(robot.network.connects == connects); // The slow pace starts over.
}

TEST_CASE("a new way starts the pause again, and no way or a stop ends it") {
    BoardRobot robot{refusing()};
    REQUIRE(refused(robot));
    robot.rest(pause_ms - 1000);
    robot.way = 2;
    robot.run(1);
    REQUIRE(refused(robot));
    CHECK(robot.network.connects == 2);
    robot.rest(2000); // The first pause would be over now.
    CHECK(robot.network.connects == 2);
    robot.way = 0;
    robot.run(2000);
    CHECK(robot.network.connects == 2);
    CHECK_FALSE(robot.talk->link().denied());

    robot.way = 3;
    robot.run(100);
    CHECK(robot.network.connects == 3);
    robot.talk->stop();
    robot.rest(pause_ms + 1000);
    CHECK(robot.network.connects == 3);
    CHECK(robot.talk->stopped());
}
