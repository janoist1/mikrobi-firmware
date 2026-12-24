#include "board_robot.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;
} // namespace

TEST_CASE("a wake phrase starts a whole turn without the button") {
    for (const unsigned model : {0U, 1U}) {
        CAPTURE(model);
        BoardRobot robot;
        REQUIRE(robot.online());
        robot.run(700);
        robot.say(model);
        REQUIRE(robot.reaches(Phase::playing));
        REQUIRE(robot.reaches(Phase::idle));
        CHECK(robot.server.violations.empty());
        CHECK(robot.hits.size() == 1);
        CHECK(robot.hits[0].model == model);
        CHECK(robot.server.trace.at(1) == (model == 0 ? "wake model_a" : "wake model_b"));
        CHECK(robot.talk->link().counts().detector_wakes == 1);
        CHECK(robot.talk->link().counts().scripted_wakes == 0);
        CHECK(robot.noted("wake") == 1);
        CHECK(robot.audio_allocations == 0);
        REQUIRE(robot.journal.size() == 1);
        CHECK(robot.journal[0].origin == diag::Origin::wake);
    }
}

TEST_CASE("the upload of a wake goes back 400 ms and never past what the protocol allows") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.run(700);
    robot.say(0);
    REQUIRE(robot.reaches(Phase::capture));
    const auto before = robot.value_of("listen_open");
    CHECK(before >= 16 * 400);
    CHECK(before <= 16 * 500);
}

TEST_CASE("the models hear three times the microphone, whatever the speech gain is") {
    BoardRobot robot;
    REQUIRE(robot.online());
    // The ramp of the fake microphone rises by 3 per 2 frames of 16 kHz, and then three times that.
    REQUIRE(robot.until([&robot] {
        const auto &pcm = robot.engine.last;
        return pcm[0] > 3000 && pcm[159] < 20'000 && pcm[159] > pcm[0];
    }));
    const auto rise = robot.engine.last[159] - robot.engine.last[0];
    CHECK(rise == doctest::Approx(159 * 1.5 * 3).epsilon(0.02));
}

TEST_CASE("nothing is heard while a capture is open, while the robot speaks and in the tail") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.run(700);
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    robot.run(20); // What was on its way.
    const auto blocks = robot.engine.blocks;
    const auto resets = robot.engine.resets;
    robot.engine.says = {1, 1}; // The voice of the robot sounds like a phrase.
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    robot.run(100);
    CHECK(robot.engine.blocks == blocks);
    CHECK(robot.hits.empty());
    // Afterwards it starts afresh, and three steps are the least for a hit.
    REQUIRE(robot.until([&robot] { return !robot.hits.empty(); }, 1000));
    CHECK(robot.engine.resets == resets + 2); // At the gap and after the hit.
    CHECK(robot.engine.blocks >= blocks + 7);
    CHECK(robot.engine.blocks <= blocks + 9);
}

TEST_CASE("a wake without a server is forgotten") {
    BoardRobot robot;
    robot.way = 0;
    robot.run(700);
    robot.say(0);
    robot.run(10);
    CHECK(robot.shared.wake.load() == 0);
    CHECK(robot.shared.heard.load() == 1); // The screen comes back nevertheless.
    robot.way = 1;
    REQUIRE(robot.online());
    robot.run(1000);
    CHECK(robot.talk->link().state().phase == Phase::idle);
    CHECK(robot.talk->link().counts().detector_wakes == 0);
}

TEST_CASE("a session that trails the capture still finds the beginning") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.run(700);
    const auto ahead = static_cast<std::uint32_t>(robot.remote.heard() / 160) + 3;
    robot.shared.wake = ahead * 2;
    REQUIRE(robot.reaches(Phase::capture));
    const auto before = robot.value_of("listen_open");
    CHECK(before >= 16 * 400);
    CHECK(before <= 16 * 500);
}

TEST_CASE("a wake task that hangs costs blocks and disturbs nobody") {
    BoardRobot robot;
    REQUIRE(robot.online());
    for (int i = 0; i < 100; ++i) {
        robot.ears.push(0, {}); // Fills the queue behind the back of the task.
    }
    CHECK(robot.ears.dropped() >= 84);
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    CHECK(robot.remote.timeouts() == 0);
}

TEST_CASE("a tap soon after a wake phrase does not end the question that begins") {
    Plan plan;
    TurnPlan turn;
    turn.endpoint_after = 0;
    plan.turns = {turn};
    for (const std::uint64_t later : {0U, 300U, 1400U}) {
        CAPTURE(later);
        BoardRobot robot{plan};
        REQUIRE(robot.online());
        robot.run(700);
        robot.say();
        robot.run(later);
        robot.press();
        robot.run(300);
        CHECK(robot.talk->link().state().phase == Phase::capture);
        CHECK(robot.talk->link().counts().questions == 0);
        CHECK(robot.talk->link().counts().uploads == 1);
        robot.press(); // The next one does.
        REQUIRE(robot.reaches(Phase::playing));
        CHECK(robot.talk->link().counts().questions == 1);
        CHECK(robot.server.violations.empty());
    }
    BoardRobot robot{plan};
    REQUIRE(robot.online());
    robot.run(700);
    robot.say();
    robot.run(1700);
    robot.press(400); // Down in time, up too late.
    robot.run(100);
    CHECK(robot.talk->link().counts().questions == 0);

    BoardRobot late{plan};
    REQUIRE(late.online());
    late.run(700);
    late.say();
    late.run(1700);
    late.press();
    late.run(100);
    CHECK(late.talk->link().counts().questions == 1);
}
