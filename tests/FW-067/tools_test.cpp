#include <algorithm>
#include <string>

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
    std::string status() {
        robot.server.call("s" + std::to_string(++asked), "status", "{}");
        run(20);
        const auto &result = robot.server.results.back();
        return result.substr(result.find(' ') + 1);
    }
    BoardRobot robot;
    Front front;
    int asked = 0;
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

TEST_CASE("a write that fails once delays the new level in the status, and the answer is true") {
    Both both;
    auto &server = both.robot.server;
    CHECK(both.status() == R"(ok {"level":50})");
    both.front.house.right_failures = 1;
    server.call("a", "volume", R"({"level":70})", 2000);
    both.run(20);
    CHECK(both.front.house.right_failures == 0);
    CHECK(both.status() == R"(ok {"level":50})");
    both.run(1100);
    CHECK(server.results.back() == R"(a ok {"level":70})");
    CHECK(both.front.house.right == 24);
    CHECK(both.status() == R"(ok {"level":70})");
    CHECK(server.violations.empty());
}

TEST_CASE("the status keeps the old level while the codec refuses the voice and the button") {
    Both both;
    auto &server = both.robot.server;
    both.run(20);
    both.front.house.codec_dead = true;
    server.call("a", "volume", R"({"level":70})", 2000);
    both.run(20);
    CHECK(both.status() == R"(ok {"level":50})");
    both.run(200);
    CHECK(both.front.line()); // The screen shows the wish.
    both.front.press(900);
    const std::uint8_t wanted = both.robot.shared.volume;
    CHECK(wanted == 80);
    CHECK(both.status() == R"(ok {"level":50})");
    both.run(2000);
    CHECK(std::count(server.results.begin(), server.results.end(), "a unknown") == 1);
    CHECK(both.status() == R"(ok {"level":50})");

    both.front.house.codec_dead = false;
    both.run(1100);
    CHECK(both.front.house.left == 16);
    CHECK(both.status() == R"(ok {"level":80})"); // The latest wish, from the button.
    both.front.press(900);
    CHECK(both.status() == R"(ok {"level":70})");
    CHECK(server.violations.empty());
}

TEST_CASE("a job, a refused write and a button in one time end with the level that sounds") {
    Both both;
    auto &server = both.robot.server;
    both.run(20);
    both.front.house.codec_dead = true;
    server.call("a", "volume", R"({"level":70})", 30'000);
    both.run(20);
    both.front.press(900);
    both.front.house.codec_dead = false;
    both.run(1100);
    CHECK(server.results == Said{R"(a ok {"level":80})"});
    CHECK(both.status() == R"(ok {"level":80})");
    CHECK(both.front.house.right == 16);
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
