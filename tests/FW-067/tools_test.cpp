#include "board_robot.hpp"
#include "front.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;
using Said = std::vector<std::string>;

// The whole robot. Its front runs beside the other tasks.
struct Both {
    explicit Both(Plan plan = {}) : robot(std::move(plan)), front(&robot.shared) {
        REQUIRE(robot.online());
        REQUIRE(robot.until([this] { return !robot.server.tools.empty(); }, 100));
    }
    void run(int ms) {
        for (int i = 0; i < ms; i += 2) {
            front.run(2);
            robot.run(2);
        }
    }
    BoardRobot robot;
    Front front;
};
Plan long_reply() {
    Plan plan;
    plan.turns[0].reply_samples = 72'000; // 3 s.
    return plan;
}
} // namespace

TEST_CASE("the server hears what this robot can do, and its volume and battery") {
    Both both;
    CHECK(both.robot.server.tools == Said{"status", "volume"});
    both.run(10);
    both.robot.server.call("a", "status", "{}");
    both.run(20);
    CHECK(both.robot.server.results == Said{R"(a ok {"level":50})"}); // Nothing is measured.
    both.front.supply.cell(4200, true);
    both.run(2100);
    both.robot.server.call("b", "status", "{}");
    both.run(20);
    CHECK(both.robot.server.results.back() == R"(b ok {"level":50,"battery":100,"charging":true})");
    CHECK(both.robot.server.violations.empty());
}

TEST_CASE("a volume by voice reaches the codec during a reply, shows and disturbs nothing") {
    Both both{long_reply()};
    auto &server = both.robot.server;
    both.robot.press();
    REQUIRE(both.robot.reaches(Phase::playing));
    server.call("a", "volume", R"({"level":70})");
    both.run(20);
    CHECK(server.results == Said{R"(a ok {"level":70})"});
    CHECK(both.front.house.left == 24);
    both.run(200);
    CHECK(both.front.line());
    CHECK(both.robot.talk->link().state().phase == Phase::playing);
    REQUIRE(both.robot.reaches(Phase::idle));
    CHECK(both.robot.talk->link().counts().completed == 1);
    CHECK(both.robot.rig.duplex.playback().counts().underruns == 0);

    server.call("b", "volume", R"({"level":0})"); // The softest that the button has, too.
    both.run(20);
    CHECK(server.results.back() == R"(b ok {"level":10})");
    CHECK(both.front.house.left == 72);
    both.front.press(900); // The button goes on from there.
    CHECK(both.robot.shared.volume == 20);
    CHECK(server.violations.empty());
}

TEST_CASE("a codec that does not answer leaves the outcome open and the turn alone") {
    Both both;
    auto &server = both.robot.server;
    both.run(20);
    both.front.house.codec_dead = true;
    server.call("a", "volume", R"({"level":70})", 500);
    both.robot.press();
    REQUIRE(both.robot.reaches(Phase::capture));
    both.run(480);
    CHECK(server.results.empty());
    both.run(40);
    CHECK(server.results == Said{"a unknown"});
    REQUIRE(both.robot.reaches(Phase::idle));
    CHECK(both.robot.talk->link().counts().completed == 1);
    both.front.house.codec_dead = false;
    both.run(1100);
    CHECK(both.front.house.left == 24); // It has it now, and the server is not told twice.
    CHECK(server.results.size() == 1);
    CHECK(server.violations.empty());
}

TEST_CASE("a job outlives its session, and the next one may ask for its outcome") {
    Both both;
    auto &server = both.robot.server;
    both.run(20);
    server.call("a", "volume", R"({"level":70})", 30'000);
    both.robot.run(20); // The front is slow today.
    both.robot.way = 0;
    both.robot.run(50);
    CHECK_FALSE(both.robot.talk->link().online());
    both.run(20);
    CHECK(both.front.house.left == 24);
    both.robot.way = 2;
    REQUIRE(both.robot.online());
    both.run(50);
    CHECK(server.tools.size() == 2); // Told again.
    CHECK(server.results.empty());
    server.call("a", "volume", R"({"level":70})", 30'000);
    both.run(20);
    CHECK(server.results == Said{R"(a ok {"level":70})"});
    CHECK(server.violations.empty());
}
