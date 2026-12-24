#include <doctest.h>

#include <algorithm>
#include <cstdlib>
#include <vector>

#include "media.hpp"

using namespace mikrobi;
using cues::Cue;
using hal::Status;

namespace {
struct Speaker final : audio::Output {
    Speaker() noexcept : Output(24000) {}
    bool write(const audio::Block &block, unsigned frames) noexcept override {
        loud = std::any_of(block.begin(), block.begin() + frames,
                           [](std::int16_t sample) { return std::abs(sample) > 100; });
        sounded += loud ? 1U : 0U;
        return works;
    }
    int queued(bool) noexcept override { return 0; }
    bool flush() noexcept override { return true; }
    bool loud = false, works = true;
    unsigned sounded = 0;
};

// Hears the speaker, and its echo for another 150 ms.
struct Ear final : audio::Input {
    explicit Ear(Speaker &speaker) noexcept : speaker_(speaker) {}
    unsigned rate() const noexcept override { return 16000; }
    bool start() noexcept override { return true; }
    int read(audio::Block &block) noexcept override {
        echo_ = speaker_.loud ? 15 : std::max(0, echo_ - 1);
        speaker_.loud = false;
        for (unsigned i = 0; i < 160; ++i) {
            block[i] = static_cast<std::int16_t>(echo_ == 0 ? 0 : i % 16 < 8 ? 8000 : -8000);
        }
        return 160;
    }
    void stop() noexcept override {}

  private:
    Speaker &speaker_;
    int echo_ = 0;
};

struct Robot {
    audio::SteppedClock clock;
    Speaker speaker;
    Ear ear{speaker};
    app::Media voice{clock, ear, speaker, {16 * 200}};

    Robot() { REQUIRE(voice.configure({})); }
    ~Robot() {
        voice.close();
        run(5);
        CHECK(voice.closed());
    }
    void run(int ticks) {
        for (int i = 0; i < ticks; ++i) {
            clock.step();
            voice.poll();
        }
    }
    // Ticks until the armed capture opens.
    int open() {
        int ticks = 0;
        while (!voice.open()) {
            REQUIRE(++ticks < 200);
            run(1);
        }
        return ticks;
    }
    std::uint32_t loudest() {
        voice.upload(1);
        app::Upload packet;
        for (int i = 0; i < 50; ++i) {
            run(1);
            while (voice.encode(packet) == audio::CaptureStatus::ok) {
            }
        }
        const auto peak = voice.level().peak;
        voice.close_upload();
        return peak;
    }
};
} // namespace

TEST_CASE("a start during a cue ends it, and the upload has nothing of it") {
    Robot robot;
    robot.run(80);
    robot.voice.cue(Cue::sorry);
    robot.run(5);
    const auto sounded = robot.speaker.sounded;
    CHECK(sounded > 0);
    robot.voice.arm(robot.voice.heard());
    const auto ticks = robot.open();
    CHECK(robot.speaker.sounded <= sounded + 1);
    CHECK(ticks >= 20); // The acoustic tail,
    CHECK(ticks <= 24); // and what the capture trails.
    CHECK(robot.loudest() < 50);
}

TEST_CASE("a start long after a cue still reaches back, and one without a cue opens at once") {
    for (const bool cued : {false, true}) {
        CAPTURE(cued);
        Robot robot;
        robot.run(20);
        if (cued) {
            robot.voice.cue(Cue::heard);
        }
        robot.run(100);
        const auto now = robot.voice.heard();
        robot.voice.arm(now - 16 * 400);
        CHECK(robot.voice.open() == 16U * 400);
    }
}

TEST_CASE("an automatic resume after a cue waits for its tail") {
    Robot robot;
    robot.run(20);
    robot.voice.cue(Cue::heard);
    robot.run(10);
    robot.voice.arm_resume();
    CHECK(robot.open() >= 10);
    CHECK(robot.loudest() < 50);
}

TEST_CASE("a reply ends a cue and begins at once") {
    Robot robot;
    robot.run(20);
    robot.voice.cue(Cue::sorry);
    robot.run(3);
    CHECK(robot.voice.begin(2) == Status::ok);
    CHECK_FALSE(robot.voice.sounding());
    const auto sounded = robot.speaker.sounded;
    robot.voice.cue(Cue::heard); // Never into a reply.
    robot.run(10);
    CHECK(robot.speaker.sounded == sounded);
    CHECK(robot.voice.mute(0, robot.clock.now().us).in_time);
    robot.voice.cue(Cue::heard); // The next one is heard again.
    robot.run(10);
    CHECK(robot.speaker.sounded >= sounded + 5);
}

TEST_CASE("no cue plays into an open upload") {
    Robot robot;
    robot.run(20);
    robot.voice.arm(robot.voice.heard());
    REQUIRE(robot.voice.open());
    robot.voice.cue(Cue::sorry);
    CHECK(robot.loudest() < 50);
    CHECK(robot.speaker.sounded == 0);
}

TEST_CASE("a dead speaker ends the cue and nothing else") {
    Robot robot;
    robot.run(20);
    robot.speaker.works = false;
    robot.voice.cue(Cue::sorry);
    robot.run(10);
    CHECK(robot.voice.poll() == Status::ok);
    robot.speaker.works = true;
    const auto sounded = robot.speaker.sounded;
    robot.voice.cue(Cue::sorry);
    robot.run(40);
    CHECK(robot.speaker.sounded > sounded + 20);
    robot.voice.arm(robot.voice.heard());
    robot.open();
}
