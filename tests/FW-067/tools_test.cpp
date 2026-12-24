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
    CHECK(both.robot.server.tools == Said{"status", "volume", "audio.get", "audio.set"});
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
    CHECK(server.tools.size() == 4); // Told again.
    CHECK(server.results.empty());
    server.call("a", "volume", R"({"level":70})", 30'000);
    both.run(20);
    CHECK(server.results == Said{R"(a ok {"level":70})"});
    CHECK(server.violations.empty());
}

namespace {
// The hearing of a robot whose front does not matter here.
struct Ears {
    explicit Ears(Plan plan = {}) : robot(std::move(plan)) {
        REQUIRE(robot.online());
        REQUIRE(robot.until([this] { return !robot.server.tools.empty(); }, 100));
    }
    // The answer without its ID and revision.
    std::string set(const std::string &rest) {
        const auto before = robot.server.results.size();
        robot.server.call("t" + std::to_string(++asked), "audio.set",
                          "{\"revision\":" + std::to_string(tuning().revision()) + "," + rest +
                              "}");
        REQUIRE(robot.until([&] { return robot.server.results.size() != before; }, 100));
        const auto &said = robot.server.results.back();
        const auto comma = said.find(',');
        return comma == std::string::npos ? said.substr(said.find(' ') + 1)
                                          : said.substr(comma + 1);
    }
    std::string set(const std::string &name, int value) {
        return set(R"("name":")" + name + R"(","value":)" + std::to_string(value));
    }
    tools::Tuning &tuning() { return robot.shared.tuning; }
    std::uint16_t now(tools::Knob knob) { return tuning().applied(knob); }
    // How much a sample of the ramp microphone rises within one upload.
    std::int64_t peak() {
        robot.press();
        REQUIRE(robot.reaches(Phase::playing));
        REQUIRE(robot.reaches(Phase::idle));
        return robot.value_of("speech_peak");
    }
    BoardRobot robot;
    int asked = 0;
};
using tools::Knob;
} // namespace

TEST_CASE("the hearing starts with the values of the image and of its models") {
    Ears ears;
    CHECK(ears.now(Knob::speech_gain) == 300);
    CHECK(ears.now(Knob::hold) == 200);
    CHECK(ears.now(Knob::wake_gain) == 300);
    CHECK(ears.now(Knob::wake_a) == 900);
    CHECK(ears.now(Knob::wake_b) == 900);
    CHECK(ears.tuning().settled());
}

TEST_CASE("a new hearing is in force within a pass, and factory values set all of it back") {
    Ears ears;
    CHECK(ears.set("speech_gain", 600) == R"("waits":false,"value":600})");
    CHECK(ears.set("wake_gain", 500) == R"("waits":false,"value":500})");
    CHECK(ears.set("wake_b", 700) == R"("waits":false,"value":700})");
    CHECK(ears.set("hold", 400) == R"("waits":false,"value":400})");
    CHECK(ears.set("speech_gain", 601) == "invalid");
    CHECK(ears.set(R"("factory":true)") == R"("waits":false})");
    CHECK(ears.now(Knob::speech_gain) == 300);
    CHECK(ears.now(Knob::wake_gain) == 300);
    CHECK(ears.now(Knob::wake_b) == 900);
    CHECK(ears.now(Knob::hold) == 200);
    CHECK(ears.robot.audio_allocations == 0);
    CHECK(ears.robot.server.violations.empty());
}

TEST_CASE("the server gets the speech with the new gain, and the models do not") {
    const auto rise = [](const wake::Block &pcm) { return pcm[159] - pcm[0]; };
    Ears ears;
    REQUIRE(ears.robot.until([&] {
        const auto &pcm = ears.robot.engine.last;
        return pcm[0] > 1000 && pcm[159] < 10'000 && rise(pcm) > 0;
    }));
    const auto before = rise(ears.robot.engine.last);
    ears.set("speech_gain", 100);
    const auto soft = ears.peak();
    CHECK(soft < 32'767 / 2);
    ears.set("speech_gain", 1600);
    CHECK(ears.peak() == 32'767);
    ears.set("wake_gain", 600);
    ears.robot.run(400); // The models hear nothing in the hold.
    REQUIRE(ears.robot.until([&] {
        const auto &pcm = ears.robot.engine.last;
        return pcm[0] > 1000 && pcm[159] < 20'000 && rise(pcm) > 0;
    }));
    CHECK(rise(ears.robot.engine.last) == doctest::Approx(2 * before).epsilon(0.02));
}

TEST_CASE("during a question and its reply nothing changes, and after it everything") {
    Ears ears{long_reply()};
    auto &robot = ears.robot;
    robot.run(700);
    robot.press();
    for (const auto phase : {Phase::capture, Phase::playing}) {
        CAPTURE(static_cast<int>(phase));
        REQUIRE(robot.reaches(phase));
        const auto value = 400 + 100 * static_cast<int>(phase);
        CHECK(ears.set("speech_gain", value) == R"("waits":true,"value":300})");
        CHECK(ears.set("wake_gain", value) == R"("waits":true,"value":300})");
        robot.run(30);
        CHECK(ears.now(Knob::speech_gain) == 300);
        CHECK(ears.now(Knob::wake_gain) == 300);
    }
    REQUIRE(robot.reaches(Phase::idle));
    robot.run(30);
    CHECK(ears.now(Knob::speech_gain) == 400 + 100 * static_cast<int>(Phase::playing));
    CHECK(ears.tuning().settled());
    CHECK(robot.talk->link().counts().completed == 1);
    CHECK(robot.rig.duplex.playback().counts().underruns == 0);
    CHECK(robot.server.violations.empty());
}

TEST_CASE("between the question and its reply a new hearing waits too") {
    Plan plan;
    plan.turns[0].stalls = true;
    Ears ears{plan};
    ears.robot.press();
    REQUIRE(ears.robot.reaches(Phase::thinking));
    ears.robot.run(200); // The upload is closed and nothing sounds.
    CHECK(ears.set("hold", 400) == R"("waits":true,"value":200})");
    ears.robot.run(200);
    CHECK(ears.now(Knob::hold) == 200);
    ears.robot.press(); // Enough of it.
    ears.robot.run(1);
    ears.robot.press(); // And no other question.
    REQUIRE(ears.robot.reaches(Phase::idle));
    ears.robot.run(500);
    CHECK(ears.now(Knob::hold) == 400);
}

namespace {
// Turns after which the server asks the robot to listen on, and a last one without that.
Plan conversation(std::size_t turns, const std::string &outcome = {}) {
    TurnPlan turn;
    turn.next = "listen";
    turn.outcome = outcome;
    Plan plan;
    plan.turns.assign(turns, turn);
    plan.turns.back().next = "idle";
    return plan;
}
} // namespace

TEST_CASE("a new hearing comes between two turns, and the robot listens on by itself") {
    Ears ears{conversation(3)};
    auto &robot = ears.robot;
    robot.run(700);
    ears.set("speech_gain", 1600);
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    SUBCASE("one value of each part") {
        CHECK(ears.set("speech_gain", 100) == R"("waits":true,"value":1600})");
        CHECK(ears.set("wake_b", 800) == R"("waits":true,"value":900})");
    }
    SUBCASE("factory values") { CHECK(ears.set(R"("factory":true)") == R"("waits":true})"); }
    REQUIRE(robot.until([&] { return robot.talk->link().counts().completed == 1; }));
    CHECK_FALSE(ears.tuning().settled());
    const auto ended = robot.clock.now().us;
    REQUIRE(robot.reaches(Phase::capture));
    CHECK(ears.tuning().settled());
    CHECK(robot.clock.now().us - ended < 400'000); // The hold is 200 ms of it.
    REQUIRE(robot.until([&] { return robot.talk->link().counts().completed == 3; }));
    CHECK(robot.talk->link().counts().uploads == 3);
    CHECK(robot.hits.empty());
    CHECK(robot.server.violations.empty());
}

TEST_CASE("a part that takes nothing does not stop the conversation") {
    Ears ears{conversation(2)};
    auto &robot = ears.robot;
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    ears.tuning().want(Knob::wake_gain, 600);
    robot.stuck = true;
    REQUIRE(robot.until([&] { return robot.talk->link().counts().completed == 2; }));
    CHECK_FALSE(ears.tuning().settled());
    CHECK(robot.server.violations.empty());
}

TEST_CASE("a press while the hearing changes starts one question and no second one") {
    Ears ears{conversation(2)};
    auto &robot = ears.robot;
    ears.set("hold", 100); // So the new question is open before the pause would be over.
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    ears.tuning().want(Knob::wake_gain, 600);
    robot.stuck = true;
    REQUIRE(robot.until([&] { return robot.talk->link().counts().completed == 1; }));
    robot.run(20);
    REQUIRE(robot.talk->link().state().phase == Phase::idle);
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    CHECK_FALSE(robot.talk->link().resuming());
    robot.run(300);
    CHECK(robot.talk->link().state().phase == Phase::capture);
    REQUIRE(robot.until([&] { return robot.talk->link().counts().completed == 2; }));
    robot.run(500);
    CHECK(robot.talk->link().state().phase == Phase::idle);
    CHECK(robot.talk->link().counts().uploads == 2);
    CHECK(robot.talk->link().counts().cancels == 0);
    CHECK(robot.talk->link().counts().speech_lost == 0);
    CHECK(robot.server.violations.empty());
}

TEST_CASE("a hearing that comes late cuts what was said before it") {
    for (const int gain : {300, 600}) {
        CAPTURE(gain);
        auto plan = conversation(2);
        plan.turns[0].end_after_ms = 450; // The hold is over by then.
        Ears ears{plan};
        auto &robot = ears.robot;
        robot.press();
        REQUIRE(robot.reaches(Phase::capture));
        if (gain != 300) {
            ears.set("speech_gain", gain);
        }
        REQUIRE(robot.until([&] { return robot.talk->link().counts().uploads == 2; }));
        CHECK(ears.now(Knob::speech_gain) == gain);
        const auto before = robot.value_of("listen_open"); // The samples before the opening.
        CHECK((gain == 300 ? before > 16 * 150 : before < 16 * 60));
        REQUIRE(robot.until([&] { return robot.talk->link().counts().completed == 2; }));
        CHECK(robot.server.violations.empty());
    }
}

TEST_CASE("an empty question makes no sound if the hearing changes before the next one") {
    Ears ears{conversation(2, "empty")};
    auto &robot = ears.robot;
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    ears.set("speech_gain", 600);
    REQUIRE(robot.until([&] { return robot.talk->link().counts().empty == 1; }));
    robot.rig.i2s.heard.clear();
    REQUIRE(robot.reaches(Phase::capture));
    robot.run(50);
    const auto &heard = robot.rig.i2s.heard;
    CHECK(std::all_of(heard.begin(), heard.end(), [](auto sample) { return sample == 0; }));
    CHECK(ears.now(Knob::speech_gain) == 600);
}

TEST_CASE("an upload keeps its hearing even if the face is behind") {
    Ears ears{long_reply()};
    auto &robot = ears.robot;
    robot.press();
    for (const auto phase : {Phase::capture, Phase::playing}) {
        CAPTURE(static_cast<int>(phase));
        REQUIRE(robot.reaches(phase));
        const auto face = robot.shared.expression.exchange(app::Expression::neutral);
        ears.tuning().want(Knob::hold, 400);
        robot.audio.poll();
        CHECK(ears.now(Knob::hold) == 200);
        robot.shared.expression = face;
    }
}

TEST_CASE("a question right after a change begins behind it and has one gain only") {
    Ears ears;
    ears.robot.run(700);
    ears.set("speech_gain", 600);
    ears.robot.press();
    REQUIRE(ears.robot.reaches(Phase::capture));
    CHECK(ears.robot.value_of("listen_open") < 16 * 100);
}

TEST_CASE("a phrase counts from the score that is set, for its own model only") {
    Ears ears;
    auto &robot = ears.robot;
    robot.run(700);
    robot.engine.says = {0.8F, 0.8F};
    robot.run(500);
    CHECK(robot.hits.empty());
    ears.set("wake_b", 750);
    REQUIRE(robot.until([&] { return !robot.hits.empty(); }, 500));
    CHECK(robot.hits[0].model == 1);
    robot.engine.says = {};
}

TEST_CASE("the robot is deaf for the hold that is set") {
    const auto deaf_for = [](int hold) {
        Ears ears;
        ears.set("hold", hold);
        auto &robot = ears.robot;
        robot.press();
        REQUIRE(robot.reaches(Phase::playing));
        REQUIRE(robot.reaches(Phase::idle));
        const auto blocks = robot.engine.blocks;
        const auto since = robot.clock.now().us;
        REQUIRE(robot.until([&] { return robot.engine.blocks != blocks; }, 2000));
        return static_cast<int>((robot.clock.now().us - since) / 1000);
    };
    CHECK(deaf_for(1000) - deaf_for(200) == doctest::Approx(800).epsilon(0.05));
}

TEST_CASE("the hearing outlives a session, and no other robot has it") {
    Ears ears, other;
    ears.set("hold", 400);
    ears.robot.way = 0;
    ears.robot.run(50);
    CHECK_FALSE(ears.robot.talk->link().online());
    ears.robot.way = 2;
    REQUIRE(ears.robot.online());
    ears.robot.run(50);
    CHECK(ears.now(Knob::hold) == 400);
    CHECK(ears.set("hold", 450) == R"("waits":false,"value":450})");
    CHECK(other.now(Knob::hold) == 200); // As this one after a restart.
    CHECK(other.tuning().settled());
}

TEST_CASE("an audio task that hangs leaves the outcome open") {
    Ears ears;
    ears.robot.deaf = true;
    ears.robot.server.call(
        "a", "audio.set",
        "{\"factory\":true,\"revision\":" + std::to_string(ears.tuning().revision()) + "}", 300);
    REQUIRE(ears.robot.until([&] { return !ears.robot.server.results.empty(); }, 1000));
    CHECK(ears.robot.server.results.back().find(" ok ") != std::string::npos); // Nothing to do.
    ears.robot.server.call("b", "audio.set",
                           R"({"name":"hold","value":500,"revision":)" +
                               std::to_string(ears.tuning().revision()) + "}",
                           300);
    ears.robot.until([&] { return ears.robot.server.results.size() == 2; }, 1000);
    ears.robot.deaf = false;
    ears.robot.run(500);
    CHECK(ears.now(Knob::hold) == 500);
}
