#include "board_robot.hpp"
#include "front.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

// Whether the DMA has sent anything but silence since the list was cleared.
bool sounded(const BoardRobot &robot) {
    const auto &heard = robot.rig.i2s.heard;
    return std::any_of(heard.begin(), heard.end(), [](std::int16_t s) { return s != 0; });
}
bool sounds(BoardRobot &robot, std::uint64_t ms) {
    robot.rig.i2s.heard.clear();
    robot.run(ms);
    return sounded(robot);
}
Plan ending(const std::string &outcome, const std::string &next = "idle") {
    TurnPlan turn;
    turn.outcome = outcome;
    turn.next = next;
    Plan plan;
    plan.turns = {turn};
    return plan;
}
} // namespace

TEST_CASE("without a way the button and a wake phrase answer at once, and the robot recovers") {
    BoardRobot robot;
    robot.way = 0;
    robot.run(700);
    CHECK(robot.shared.notice == cues::Notice::none);
    CHECK_FALSE(sounds(robot, 100));
    robot.press();
    CHECK(sounds(robot, 50));
    CHECK(robot.shared.notice == cues::Notice::no_wifi);
    CHECK(robot.faces.back() == app::Expression::error);
    robot.run(4100);
    CHECK(robot.shared.notice == cues::Notice::none);
    CHECK(robot.faces.back() == app::Expression::sleeping);

    robot.wifi = true;
    robot.rig.i2s.heard.clear();
    robot.say();
    robot.run(300);
    CHECK_FALSE(sounded(robot)); // It may have been a false one.
    CHECK(robot.shared.notice == cues::Notice::no_internet);

    robot.way = 1;
    REQUIRE(robot.online());
    robot.run(1);
    CHECK(robot.shared.notice == cues::Notice::none);
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    CHECK(robot.server.violations.empty());
    CHECK(robot.audio_allocations == 0);
    CHECK(robot.rig.duplex.playback().counts().underruns == 0);
}

TEST_CASE("offline and in the dark, a tap is answered and a hold only turns the volume") {
    BoardRobot robot;
    robot.way = 0;
    robot.run(700);
    Front front{&robot.shared};
    const auto dark = [&front] {
        front.idle(5 * 60'000 + 1000);
        return front.house.light == 0;
    };
    REQUIRE(dark());
    front.press(1900); // Four steps up.
    CHECK(robot.shared.volume == 90);
    front.press(3600); // And down to the softest.
    CHECK(robot.shared.volume == 10);
    CHECK(front.house.left == 72);
    CHECK_FALSE(sounds(robot, 200));
    CHECK(robot.shared.notice == cues::Notice::none);

    REQUIRE(dark());
    front.press(60);
    CHECK(sounds(robot, 300));
    const auto &heard = robot.rig.i2s.heard;
    std::array<std::int16_t, cues::Tone::rate> tone{};
    cues::Tone(cues::Cue::sorry).read(tone.data(), tone.size());
    CHECK(*std::max_element(heard.begin(), heard.end()) ==
          *std::max_element(tone.begin(), tone.end())); // Only the codec is softer.
    CHECK(robot.shared.notice == cues::Notice::no_wifi);
    front.run(200);
    CHECK(front.house.light == 100);
    CHECK(front.words());
}

TEST_CASE("a silent server, a refusal and a missing setup are three different answers") {
    Plan silent, refusing;
    silent.greeting = Plan::Greeting::silent;
    refusing.greeting = Plan::Greeting::no_upgrade;
    const auto answer = [](BoardRobot &robot) {
        robot.run(1000);
        robot.press();
        CHECK(sounds(robot, 50));
        return robot.shared.notice.load();
    };
    BoardRobot first{silent};
    CHECK(answer(first) == cues::Notice::no_server);
    BoardRobot second{refusing};
    CHECK(answer(second) == cues::Notice::refused);
    BoardRobot third{{}, ""};
    CHECK(answer(third) == cues::Notice::no_setup);
}

TEST_CASE("the start of listening makes no sound and keeps the beginning of the question") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.run(700);
    robot.rig.i2s.heard.clear();
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    robot.run(100);
    CHECK_FALSE(sounded(robot));
}

TEST_CASE("an empty question ends with a sound, but not if the microphone opens again") {
    for (const bool listens : {false, true}) {
        CAPTURE(listens);
        BoardRobot robot{ending("empty", listens ? "listen" : "idle")};
        REQUIRE(robot.online());
        robot.press();
        REQUIRE(robot.reaches(Phase::capture));
        robot.rig.i2s.heard.clear();
        REQUIRE(robot.until([&robot] { return robot.talk->link().counts().empty == 1; }));
        CHECK(robot.shared.notice == cues::Notice::unclear);
        if (listens) {
            REQUIRE(robot.reaches(Phase::capture));
        }
        robot.run(50);
        CHECK(sounded(robot) != listens);
        CHECK(robot.server.violations.empty());
    }
}

TEST_CASE("a turn that fails or breaks is told") {
    BoardRobot failing{ending("failed")};
    REQUIRE(failing.online());
    failing.press();
    REQUIRE(failing.until([&failing] { return failing.talk->link().counts().failed == 1; }));
    CHECK(sounds(failing, 50));
    CHECK(failing.shared.notice == cues::Notice::failed);

    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    robot.way = 0;
    CHECK(sounds(robot, 50));
    CHECK(robot.shared.notice == cues::Notice::no_wifi);
}

TEST_CASE("the end of a question is heard while the robot thinks") {
    TurnPlan turn;
    turn.stalls = true;
    Plan plan;
    plan.turns = {turn};
    BoardRobot robot{plan};
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::thinking));
    CHECK(sounds(robot, 50));
    CHECK(robot.shared.notice == cues::Notice::none);
    robot.press(); // Cancels and listens. The user knows that.
    REQUIRE(robot.reaches(Phase::capture));
    CHECK_FALSE(sounds(robot, 200));
    // The same again, so a cancel takes no later cue away.
    REQUIRE(robot.reaches(Phase::thinking));
    CHECK(sounds(robot, 50));
}

TEST_CASE("what is said while the button is down gets into the upload") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.run(700);
    for (const std::uint32_t held : {0U, 100U, 400U, 690U}) {
        CAPTURE(held);
        robot.press(held);
        REQUIRE(robot.reaches(Phase::capture));
        const auto before = robot.value_of("listen_open");
        const auto wanted = std::min<std::int64_t>(16 * held, 8000);
        CHECK(before >= wanted - 16);
        CHECK(before <= std::min<std::int64_t>(wanted + 16 * 60, 8000));
        robot.press();
        REQUIRE(robot.reaches(Phase::idle));
        robot.run(1500);
    }
    CHECK(robot.server.violations.empty());
}

TEST_CASE("a tap that went down in the tail of a cue keeps what is clean") {
    BoardRobot robot{ending("empty")};
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.until([&robot] { return robot.talk->link().counts().empty == 1; }));
    robot.run(230 + 400); // The cue, its tail and some more.
    robot.press(350);
    REQUIRE(robot.reaches(Phase::capture));
    const auto before = robot.value_of("listen_open");
    CHECK(before >= 16 * 100);
    CHECK(before <= 16 * 260);
    CHECK(robot.server.violations.empty());
}

TEST_CASE("a wake phrase that nobody meant ends without a sound and without a word") {
    for (const bool tapped : {false, true}) {
        CAPTURE(tapped);
        Plan plan = ending("empty");
        plan.turns[0].timeout = true;
        BoardRobot robot{plan};
        REQUIRE(robot.online());
        robot.run(700);
        robot.rig.i2s.heard.clear();
        robot.say();
        REQUIRE(robot.reaches(Phase::capture));
        if (tapped) {
            robot.press();
        }
        REQUIRE(robot.until([&robot] { return robot.talk->link().counts().empty == 1; }));
        CHECK(robot.talk->link().counts().questions == 0);
        CHECK(robot.shared.notice == (tapped ? cues::Notice::unclear : cues::Notice::none));
        robot.run(300);
        CHECK(sounded(robot) == tapped);
    }
}

// The owner stopped a tale, said nothing, and the robot complained (alpha.8).
TEST_CASE("silence after the press that stopped a reply ends without a sound and without a word") {
    for (const bool spoken : {false, true}) {
        CAPTURE(spoken);
        Plan plan;
        plan.turns[0].reply_samples = 240'000;
        plan.turns.push_back(ending("empty").turns[0]);
        plan.turns[1].timeout = !spoken;
        BoardRobot robot{plan};
        REQUIRE(robot.online());
        robot.press();
        REQUIRE(robot.reaches(Phase::playing));
        robot.run(300);
        robot.press();
        REQUIRE(robot.reaches(Phase::capture));
        robot.run(100);
        robot.rig.i2s.heard.clear();
        REQUIRE(robot.until([&robot] { return robot.talk->link().counts().empty == 1; }));
        CHECK(robot.shared.notice == (spoken ? cues::Notice::unclear : cues::Notice::none));
        robot.run(300);
        CHECK_FALSE(sounded(robot));
    }
}
