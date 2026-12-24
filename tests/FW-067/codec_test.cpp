#include "board_robot.hpp"
#include "front.hpp"

// A codec that stops while the I2S transfer runs on.
namespace {
using namespace mikrobi;
using namespace mikrobi::test;
using app::Expression;
using session::Phase;
constexpr std::uint64_t never = UINT64_MAX;

// The robot and its front on the same codec.
struct Whole {
    explicit Whole(Plan plan = {})
        : robot(std::move(plan)), front(&robot.shared, &robot.rig.codec) {
        REQUIRE(robot.online());
        run(100);
    }
    void step() {
        front.run(2);
        robot.run(2);
    }
    void run(int ms) {
        for (int i = 0; i < ms; i += 2) {
            step();
        }
    }
    template <class Done> bool until(Done done, int ms) {
        for (int i = 0; i < ms && !done(); i += 2) {
            step();
        }
        return done();
    }
    bool fails(int ms = 5000) {
        const auto before = robot.noted("audio_failed");
        return until([&] { return robot.noted("audio_failed") > before; }, ms);
    }
    bool recovers(int ms) {
        return until([this] { return robot.shared.sound == ports::Shared::Sound::running; }, ms);
    }
    bool sounds() const {
        const auto &chip = robot.rig.chip.registers;
        return chip.at(0x02) == 0 && chip.at(0x04) == 0x3c && chip.at(0x19) == 0x32;
    }
    void talk() {
        robot.press();
        REQUIRE(until([this] { return phase() == Phase::playing; }, 20'000));
        REQUIRE(until([this] { return phase() == Phase::idle; }, 20'000));
    }
    Phase phase() const { return robot.talk->link().state().phase; }
    std::size_t opened() const {
        const auto &log = robot.rig.i2s.log;
        return static_cast<std::size_t>(std::count(log.begin(), log.end(), "open"));
    }
    BoardRobot robot;
    Front front;
};
Plan long_reply() {
    Plan plan;
    plan.turns[0].reply_samples = 240'000; // 10 s.
    return plan;
}
} // namespace

TEST_CASE("a healthy codec is only read, and the audio never starts again") {
    Whole whole;
    CHECK(whole.front.part->codec_known());
    const auto writes = whole.robot.rig.chip.writes.size();
    const auto reads = whole.robot.rig.chip.probes;
    whole.run(20'000);
    CHECK(whole.robot.rig.chip.probes - reads == 40); // Four registers every two seconds.
    CHECK(whole.robot.rig.chip.writes.size() == writes);
    CHECK(whole.opened() == 1);
    CHECK(whole.robot.vitals().faults == 0);
    CHECK(whole.robot.audio_allocations == 0);
}

TEST_CASE("a codec that was reset is found and set up again, with the volume of before") {
    Whole whole;
    whole.robot.shared.volume = 70;
    whole.run(20);
    whole.robot.rig.chip.reset();
    REQUIRE(whole.fails());
    CHECK(whole.robot.value_of("audio_failed") ==
          static_cast<int>(audio::driver::Step::codec_lost));
    REQUIRE(whole.recovers(1000)); // At once, because the audio had run for long.
    whole.run(100);
    CHECK(whole.sounds());
    CHECK(whole.robot.rig.chip.registers[0x1a] == 24);
    CHECK(whole.robot.faces.back() == Expression::neutral);
    whole.talk();
    whole.run(20'000);
    CHECK(whole.opened() == 2);
    CHECK(whole.robot.noted("audio_back") == 1);
}

TEST_CASE("a restart of the codec keeps the hearing that somebody has set") {
    using tools::Knob;
    Whole whole;
    auto &hearing = whole.robot.shared.tuning;
    hearing.want(Knob::speech_gain, 100);
    hearing.want(Knob::hold, 400);
    REQUIRE(whole.until([&] { return hearing.settled(); }, 100));
    whole.talk();
    const auto soft = whole.robot.server.upload_peak();
    whole.robot.rig.chip.reset();
    REQUIRE(whole.fails());
    REQUIRE(whole.recovers(1000));
    whole.run(100);
    CHECK(hearing.applied(Knob::speech_gain) == 100);
    CHECK(hearing.applied(Knob::hold) == 400);
    whole.talk(); // With the gain of the image this question would be three times as loud.
    CHECK(whole.robot.server.upload_peak() == doctest::Approx(soft).epsilon(0.05));
}

TEST_CASE("one disturbed check restarts nothing") {
    Whole whole;
    auto &chip = whole.robot.rig.chip;
    const auto reads = chip.probes;
    chip.answers_at = never;
    REQUIRE(whole.until([&] { return chip.probes > reads; }, 3000));
    chip.answers_at = 0;
    whole.run(10'000);
    CHECK(whole.opened() == 1);
    CHECK(whole.robot.vitals().faults == 0);
}

TEST_CASE("a reply is never cut for a codec that does not answer, because it may still sound") {
    Whole whole{long_reply()};
    whole.robot.press();
    REQUIRE(whole.until([&] { return whole.phase() == Phase::playing; }, 20'000));
    whole.robot.rig.chip.answers_at = never;
    REQUIRE(whole.until(
        [&] {
            REQUIRE((whole.robot.vitals().faults == 0 || whole.phase() == Phase::idle));
            return whole.robot.vitals().faults != 0;
        },
        20'000));
    CHECK(whole.robot.talk->link().counts().completed == 1);
    CHECK(whole.robot.talk->link().counts().broken == 0);
    whole.robot.rig.chip.answers_at = 0;
    REQUIRE(whole.recovers(6000));
    CHECK(whole.sounds());
    whole.run(100);
    whole.talk();
    CHECK(whole.robot.server.violations.empty());
}

TEST_CASE("a codec that was reset in a reply starts again at once, and the reply ends") {
    Whole whole{long_reply()};
    whole.run(4000);
    whole.robot.press();
    REQUIRE(whole.until([&] { return whole.phase() == Phase::playing; }, 20'000));
    whole.run(500);
    whole.robot.rig.chip.reset();
    REQUIRE(whole.until([&] { return whole.opened() == 2; }, 4500)); // Of the 10 s of the reply.
    REQUIRE(whole.recovers(1000));
    whole.run(100);
    CHECK(whole.sounds());
    CHECK(whole.phase() == Phase::idle);
    CHECK(whole.robot.talk->link().counts().completed == 0);
    CHECK(whole.robot.talk->link().counts().broken == 1);
    CHECK(whole.robot.shared.expression == Expression::error); // Nobody waits for the rest.
    // The restart holds the session up for too long, so it connects again.
    REQUIRE(whole.until([&] { return whole.robot.talk->link().online(); }, 2000));
    whole.robot.server.plan.turns[0].reply_samples = 24'000;
    whole.talk();
    CHECK(whole.opened() == 2);
    CHECK(whole.robot.server.violations.empty());
}

TEST_CASE("a bus that comes back during a reply needs no restart after it") {
    Whole whole{long_reply()};
    whole.robot.press();
    REQUIRE(whole.until([&] { return whole.phase() == Phase::playing; }, 20'000));
    whole.robot.rig.chip.answers_at = never;
    REQUIRE(whole.until([&] { return whole.robot.shared.lost != 0; }, 6000));
    whole.robot.rig.chip.answers_at = 0;
    REQUIRE(whole.until([&] { return whole.phase() == Phase::idle; }, 20'000));
    whole.run(5000);
    CHECK(whole.opened() == 1);
    CHECK(whole.robot.vitals().faults == 0);
}

TEST_CASE("a question into a dead microphone ends at once and not in silence") {
    Whole whole;
    whole.run(6000);
    whole.robot.press();
    REQUIRE(whole.until([&] { return whole.phase() == Phase::capture; }, 1000));
    whole.robot.rig.chip.reset();
    whole.robot.shared.lost = whole.robot.shared.starts.load(); // The front finds it just now.
    whole.run(20);
    CHECK(whole.robot.vitals().faults == 1);
    CHECK(whole.phase() == Phase::idle);
    CHECK(whole.robot.faces.back() == Expression::error);
    REQUIRE(whole.recovers(1000));
    whole.run(100);
    whole.talk();
}

TEST_CASE("a dead codec shows the error, is tried three times and then once a minute") {
    Whole whole;
    whole.robot.rig.chip.answers_at = never;
    REQUIRE(whole.fails());
    whole.run(17'000);
    CHECK(whole.opened() == 4); // The first start and three attempts.
    const auto faces = whole.robot.faces.size();
    CHECK(whole.robot.faces.back() == Expression::error);
    whole.run(40'000);
    CHECK(whole.opened() == 4);
    whole.run(70'000);
    CHECK(whole.opened() == 5);
    CHECK(whole.robot.faces.size() == faces); // The face stays.
    CHECK(whole.robot.noted("audio_failed") == 1);

    whole.robot.rig.chip.answers_at = 0;
    REQUIRE(whole.recovers(61'000)); // Without anybody's help.
    whole.run(100);
    CHECK(whole.sounds());
    whole.talk();
}

TEST_CASE("wrong values that persist end the judging and not the sound") {
    Whole whole;
    REQUIRE(whole.front.part->codec_known());
    whole.robot.rig.chip.write_only = true; // It sounds, and reads back nonsense.
    whole.run(30'000);
    CHECK(whole.opened() == 4); // The first start and three attempts.
    CHECK(whole.robot.noted("codec_doubted") == 1);
    CHECK(whole.robot.vitals().audio);
    CHECK(whole.robot.faces.back() == Expression::neutral);
    whole.talk();
    whole.run(130'000); // Also after the minute that forgives.
    CHECK(whole.opened() == 4);
    CHECK(whole.robot.vitals().audio);
    whole.robot.rig.chip.write_only = false;
    whole.run(5000);
    whole.robot.rig.chip.reset();
    whole.run(10'000);
    CHECK(whole.opened() == 4); // Until the next boot.
    CHECK(whole.robot.noted("codec_doubted") == 1);

    whole.robot.rig.chip.answers_at = never; // This still counts.
    REQUIRE(whole.fails());
    whole.robot.rig.chip.answers_at = 0;
    REQUIRE(whole.recovers(6000));
    whole.run(100);
    CHECK(whole.sounds());
}

TEST_CASE("a minute of sound forgives, so the next resets are repaired quickly again") {
    Whole whole;
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 3; ++i) {
            whole.robot.rig.chip.reset();
            REQUIRE(whole.fails());
            REQUIRE(whole.recovers(6000));
        }
        whole.run(61'000);
    }
    CHECK(whole.opened() == 7);
    CHECK(whole.sounds());
    CHECK(whole.robot.noted("codec_doubted") == 0);
}

TEST_CASE("a chip whose registers never read back is not restarted, unless it stops answering") {
    Rig rig;
    rig.chip.write_only = true;
    REQUIRE(rig.start());
    Front front{nullptr, &rig.codec};
    front.shared.starts = 1;
    front.run(20'000);
    CHECK_FALSE(front.part->codec_known());
    CHECK(front.shared.lost == 0);
    rig.chip.answers_at = never;
    front.run(4100);
    CHECK(front.shared.lost == 1);
}

TEST_CASE("a finding about an earlier start is out of date") {
    Whole whole;
    whole.robot.rig.i2s.tx_dead = true;
    REQUIRE(whole.fails());
    whole.robot.rig.i2s.tx_dead = false;
    const auto old = whole.robot.shared.starts.load();
    REQUIRE(whole.recovers(6000));
    REQUIRE(whole.robot.shared.starts == old + 1);
    whole.robot.shared.lost = old;
    whole.run(5000);
    CHECK(whole.opened() == 2);
}
