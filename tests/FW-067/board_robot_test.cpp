#include "board_robot.hpp"
#include "traces.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

struct WaitingBells final : app::Bells {
    void ring_audio() noexcept override {}
    void ring_caller() noexcept override {}
    void await_audio(std::uint32_t) noexcept override {}
};

Traces told_by_board(Story story) {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.run(500);
    robot.press();
    if (story == Story::loss) {
        REQUIRE(robot.reaches(Phase::capture));
        robot.run(200);
        robot.way = 0;
        robot.run(50);
        robot.way = 2;
        REQUIRE(robot.online());
    } else {
        REQUIRE(robot.reaches(Phase::playing));
        if (story == Story::abort) {
            robot.run(200);
            robot.press();
        }
        REQUIRE(robot.reaches(Phase::idle));
    }
    CHECK(robot.server.violations.empty());
    return {robot.decisions(), robot.server.trace};
}
} // namespace

TEST_CASE("the board and the sim tell the same story of a turn, an abort and a lost network") {
    for (const auto story : {Story::turn, Story::abort, Story::loss}) {
        CAPTURE(static_cast<int>(story));
        const auto sim = told_by_sim(story);
        const auto board = told_by_board(story);
        CHECK(board.robot == sim.robot);
        CHECK(board.server == sim.server);
    }
}

TEST_CASE("one turn on the board: faces, marks and no allocation in the audio task") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    robot.run(10);
    using app::Expression;
    // It thinks for a moment between the last sound and the end of the turn, as the sim does.
    CHECK(robot.faces == std::vector{Expression::sleeping, Expression::neutral,
                                     Expression::listening, Expression::buffering,
                                     Expression::speaking, Expression::thinking,
                                     Expression::neutral});
    CHECK(robot.audio_allocations == 0);
    CHECK(robot.remote.timeouts() == 0);
    REQUIRE(robot.journal.size() == 1);
    const auto &turn = robot.journal[0];
    CHECK(turn.origin == diag::Origin::button);
    CHECK(turn.outcome == diag::Outcome::ok);
    CHECK_FALSE(turn.incomplete);
    const auto submitted = turn.at_us(diag::Event::first_pcm_submitted);
    const auto progress = turn.at_us(diag::Event::tx_progress);
    REQUIRE((submitted && progress));
    CHECK(*progress > *submitted);
    // The whole reply left the DMA. Only the padding of the last packet did not.
    CHECK(robot.rig.duplex.playback().counts().underruns == 0);
}

TEST_CASE("the button stops the reply on the board, and the robot listens again") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    robot.run(100);
    robot.faces.clear();
    CHECK(robot.shared.loudness > 0);
    robot.press();
    robot.run(1);
    CHECK(robot.shared.loudness == 0);
    CHECK(robot.rig.duplex.playback().queued() <= 2 * audio::driver::block_frames);
    REQUIRE(robot.reaches(Phase::capture));
    robot.run(1);
    using app::Expression;
    CHECK(robot.faces ==
          std::vector{Expression::neutral, Expression::attention, Expression::listening});
    CHECK(robot.talk->link().counts().cancels == 1);
    CHECK(robot.audio_allocations == 0);
    CHECK(robot.server.violations.empty());
}

TEST_CASE("the board amplifies the speech, and the log shows it") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.run(700); // The fake microphone gives a ramp that ends at 30011.
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    const auto value = [&robot](const std::string &name) {
        const auto &events = robot.log.events;
        const auto at = std::find_if(events.begin(), events.end(),
                                     [&name](const app::Event &e) { return e.name == name; });
        return at == events.end() ? -1 : at->value;
    };
    CHECK(value("speech_peak") == 32767);
    CHECK(value("speech_clips") > 0); // Without the gain nothing would reach full scale.
    CHECK(value("speech_rms") > 0);
}

TEST_CASE("without a bearer the robot never connects and shows an error") {
    BoardRobot robot{{}, ""};
    robot.run(3000);
    robot.press();
    robot.run(100);
    CHECK(robot.network.connects == 0);
    CHECK(robot.faces.back() == app::Expression::error);
    CHECK(robot.server.trace.empty());
}

TEST_CASE("a lost network silences the reply at once, and no turn starts until it is back") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    robot.run(100);
    robot.way = 0;
    robot.run(1);
    CHECK_FALSE(robot.talk->link().online());
    CHECK(robot.faces.back() == app::Expression::error); // While it says why.
    const auto written = robot.rig.duplex.playback().queued();
    CHECK(written <= 2 * audio::driver::block_frames); // What the DMA had taken.
    const auto connects = robot.network.connects;
    robot.press(); // Nobody is there to talk to.
    robot.run(5000);
    CHECK(robot.network.connects == connects);
    CHECK_FALSE(robot.talk->link().online());

    robot.way = 3;
    REQUIRE(robot.online());
    robot.run(300);
    CHECK(robot.talk->link().state().phase == Phase::idle); // The press is forgotten.
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    CHECK(robot.server.violations.empty());
}

TEST_CASE("another way to the server replaces the session, also after a denial") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.way = 2;
    robot.run(1);
    CHECK_FALSE(robot.talk->link().online());
    REQUIRE(robot.online());
    CHECK(robot.network.connects == 2);

    robot.server.plan.greeting = Plan::Greeting::no_upgrade;
    robot.way = 3;
    REQUIRE(robot.until([&robot] { return robot.talk->link().denied(); }));
    CHECK(robot.talk->doubts_time());
    CHECK_FALSE(robot.talk->doubts_time());
    robot.run(10'000);
    CHECK(robot.network.connects == 3);
    CHECK(robot.faces.back() == app::Expression::error);
    robot.server.plan.greeting = Plan::Greeting::accept;
    robot.way = 4;
    REQUIRE(robot.online());
    CHECK_FALSE(robot.talk->doubts_time());
}

TEST_CASE("an audio task that hangs fails the turn in a bounded time and not the robot") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    robot.deaf = true;
    const auto start = robot.clock.now().us;
    robot.run(1);
    // The poll, the mute and what else one pass asks for. None of them waits any longer.
    CHECK(robot.clock.now().us - start < 10 * app::RemoteVoice::limit_us);
    CHECK(robot.remote.timeouts() > 0);
    robot.run(5);
    CHECK_FALSE(robot.talk->link().state().phase == Phase::playing);
    robot.deaf = false;
    REQUIRE(robot.online());
    REQUIRE(robot.reaches(Phase::idle));
    robot.run(500);
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
}

TEST_CASE("a transfer that stands still ends the turn, and the driver starts again") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    robot.rig.i2s.tx_dead = true;
    REQUIRE(
        robot.until([&robot] { return robot.talk->link().state().phase != Phase::playing; }, 1000));
    robot.rig.i2s.tx_dead = false;
    REQUIRE(robot.until([&robot] { return robot.noted("audio_back") == 1; }));
    REQUIRE(robot.online());
    robot.run(100);
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    CHECK(robot.rig.duplex.stalls() == 1);
}

TEST_CASE("a codec that is dead at the start shows an error and refuses turns until it is back") {
    BoardRobot robot{{}, "synthetic", 5'000'000};
    REQUIRE(robot.online());
    robot.press();
    robot.run(200);
    REQUIRE(robot.rig.chip.time < 5'000'000);
    CHECK(robot.talk->link().state().phase == Phase::idle);
    CHECK(robot.faces == std::vector{app::Expression::error});
    CHECK(robot.noted("talk") == 0);
    CHECK(robot.noted("audio_failed") == 1);

    REQUIRE(robot.until([&robot] { return robot.noted("audio_back") != 0; }));
    robot.run(3000);
    CHECK(robot.noted("audio_failed") == 1); // Once, not once per attempt.
    CHECK(robot.noted("audio_back") == 1);
    CHECK(robot.faces.back() == app::Expression::neutral);
    CHECK(robot.noted("talk") == 0); // The press is forgotten.
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
}

TEST_CASE("a microphone that stands still ends the turn and the listening face") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::capture));
    robot.run(100);
    robot.rig.i2s.rx_dead = robot.rig.i2s.tx_dead = true;
    const auto start = robot.clock.now().us;
    REQUIRE(robot.until([&robot] { return robot.faces.back() == app::Expression::error; }));
    CHECK(robot.clock.now().us - start < 200'000);
    robot.run(3000);
    CHECK(robot.faces.back() == app::Expression::error);
    CHECK(robot.talk->link().state().phase == Phase::idle);
    CHECK(robot.noted("audio_failed") == 1);
    robot.rig.i2s.rx_dead = robot.rig.i2s.tx_dead = false;
    REQUIRE(robot.until([&robot] { return robot.noted("audio_back") == 1; }));
    REQUIRE(robot.online());
    robot.run(100); // The microphone starts a new clock, and no turn may reach across it.
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
}

TEST_CASE("a start that the audio task never saw ends at once") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.deaf = true;
    robot.press();
    robot.run(1);
    robot.deaf = false;
    robot.run(5);
    CHECK(robot.noted("talk") == 1);
    CHECK(robot.talk->link().state().phase == Phase::idle);
    CHECK(robot.faces.back() == app::Expression::error); // As for any lost turn.
    robot.run(4100);
    CHECK(robot.faces.back() == app::Expression::neutral);
    REQUIRE(robot.online());
    robot.press();
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
}

TEST_CASE("the first sound is marked when the DMA has sent the first block of the reply") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.press();
    const auto &heard = robot.rig.i2s.heard;
    const auto sounds = [&heard] {
        return std::any_of(heard.begin(), heard.end(), [](std::int16_t s) { return s != 0; });
    };
    REQUIRE(robot.until(sounds));
    // The DMA began with this block at most one pass ago.
    const auto began = robot.clock.now().us;
    REQUIRE(robot.reaches(Phase::idle));
    robot.run(10);
    const auto marked = robot.journal[0].at_us(diag::Event::tx_progress);
    REQUIRE(marked.has_value());
    CHECK(*marked >= began + 9'000);
    CHECK(*marked <= began + 11'000);
}

TEST_CASE("the vitals follow the samples, the faults and the first session") {
    BoardRobot robot;
    CHECK(robot.vitals().audio);
    CHECK_FALSE(robot.vitals().ready.has_value());
    REQUIRE(robot.online());
    const auto ready = robot.vitals().ready;
    REQUIRE(ready.has_value());
    CHECK(ready->us == robot.clock.now().us);
    robot.press();
    for (int i = 0; i < 1500; ++i) {
        robot.pass();
        REQUIRE(robot.vitals().audio);
    }
    robot.way = 0; // No network is no fault, and the first session stays the first.
    robot.run(100);
    robot.way = 2;
    REQUIRE(robot.online());
    CHECK(robot.vitals().ready->us == ready->us);
    CHECK(robot.vitals().faults == 0);

    robot.rig.i2s.tx_dead = true; // One direction is enough.
    robot.run(300);
    CHECK_FALSE(robot.vitals().audio);
    CHECK(robot.vitals().faults >= 1);
    robot.rig.i2s.tx_dead = false;
    REQUIRE(robot.until([&robot] { return robot.vitals().audio; }));
    const auto faults = robot.vitals().faults;
    robot.run(1000);
    CHECK(robot.vitals().audio);
    CHECK(robot.vitals().faults == faults);
}

TEST_CASE("the vitals see a dead microphone, also while the robot speaks") {
    for (const bool speaks : {false, true}) {
        CAPTURE(speaks);
        BoardRobot robot;
        REQUIRE(robot.online());
        if (speaks) {
            robot.press();
            REQUIRE(robot.reaches(Phase::playing));
        }
        REQUIRE(robot.vitals().audio);
        robot.rig.i2s.rx_dead = true;
        const auto start = robot.clock.now().us;
        REQUIRE(robot.until([&robot] { return !robot.vitals().audio; }));
        CHECK(robot.clock.now().us - start < 300'000);
    }
}

TEST_CASE("the vitals see an audio task that hangs") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.deaf = true;
    const auto start = robot.clock.now().us;
    REQUIRE(robot.until([&robot] { return !robot.vitals().audio; }));
    CHECK(robot.clock.now().us - start < 500'000);
    CHECK(robot.vitals().faults > 0);
    robot.deaf = false;
    REQUIRE(robot.until([&robot] { return robot.vitals().audio; }));
}

TEST_CASE("a dead codec shows in the vitals, and the robot is online all the same") {
    BoardRobot robot{{}, "synthetic", 20'000'000};
    REQUIRE(robot.online());
    robot.run(100);
    CHECK_FALSE(robot.vitals().audio);
    CHECK(robot.vitals().faults >= 1);
    CHECK(robot.vitals().ready.has_value());
    CHECK(robot.faces.back() == app::Expression::error);
}

TEST_CASE("the time of the last good pass may wrap or be newer than the question") {
    ports::Shared shared;
    WaitingBells bells;
    const Chip chip;
    const ChipClock clock{chip};
    const app::RemoteVoice remote{bells, clock};
    shared.sound = ports::Shared::Sound::running;
    shared.well_ms = UINT32_MAX - 50;
    const std::uint64_t wrap = std::uint64_t{1} << 32U;
    CHECK(ports::vitals(shared, remote, {(wrap + 149) * 1000}).audio);
    CHECK_FALSE(ports::vitals(shared, remote, {(wrap + 150) * 1000}).audio);
    CHECK(ports::vitals(shared, remote, {(wrap - 60) * 1000}).audio);
}

TEST_CASE("the radio waits for the first start of the audio, but not for ever") {
    using Sound = ports::Shared::Sound;
    ports::Shared shared;
    CHECK_FALSE(ports::radio_may_start(shared, {500}, {500}));
    CHECK_FALSE(ports::radio_may_start(shared, {500}, {3'000'499}));
    CHECK(ports::radio_may_start(shared, {500}, {3'000'500}));
    for (const auto result : {Sound::running, Sound::failed}) {
        shared.sound = result;
        CHECK(ports::radio_may_start(shared, {500}, {500}));
    }
}

TEST_CASE("stopping ends within its limit, even if the network never gives anything back") {
    BoardRobot robot;
    REQUIRE(robot.online());
    robot.port.hangs = true;
    const auto start = robot.clock.now().us;
    robot.talk->stop();
    REQUIRE(robot.until([&robot] { return robot.talk->stopped(); }));
    CHECK_FALSE(robot.talk->link().closed());
    CHECK(robot.clock.now().us - start < 2'100'000);
    robot.port.hangs = false;
}
