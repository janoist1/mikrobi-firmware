#include <doctest.h>

#include <algorithm>
#include <memory>
#include <string>

#include "clocks.hpp"
#include "media.hpp"
#include "memory_network.hpp"
#include "mikrobi/app/link.hpp"
#include "mikrobi/diagnostics/journal.hpp"
#include "track.hpp"

namespace {
using namespace mikrobi;
using diag::Event;
using session::Phase;

// The shared turn with a recorder and a microphone that a test can speak into.
struct Marked {
    explicit Marked(test::Plan plan) : server(std::move(plan)) {
        app::Link::Config config;
        config.endpoint.host[0] = 'r';
        config.endpoint.port = 8443;
        config.bearer = "synthetic";
        link = std::make_unique<app::Link>(
            app::Link::Ports{network, clock, voice, log, slot(0), slot(1), &recorder}, config,
            [](std::uint8_t *out, std::size_t size) {
                std::fill_n(out, size, std::uint8_t{0x5a});
                return true;
            });
        link->start();
    }
    ~Marked() {
        link->stop();
        until([this] { return link->closed(); });
        voice.close();
        until([this] {
            voice.poll();
            return voice.closed();
        });
    }
    wss::Slot slot(std::uint16_t index) {
        const auto buffer = buffers.buffer(index);
        return {buffer, buffers.core_data(buffer.handle)};
    }
    template <class Done> bool until(Done done) {
        for (int i = 0; i < 30'000 && !done(); ++i) {
            link->poll();
            journal.poll(recorder);
            clock.advance(1000);
        }
        return done();
    }
    bool reaches(Phase phase) {
        return until([this, phase] { return link->state().phase == phase; });
    }
    void say(unsigned ms) {
        track.say(std::make_shared<const app::Clip>(std::size_t{16} * ms, std::int16_t{5000}));
    }
    std::uint64_t at(std::size_t turn, Event event) const {
        const auto time = journal[turn].at_us(event);
        CAPTURE(static_cast<int>(event));
        REQUIRE(time.has_value());
        return *time;
    }

    host::SteppedClock clock;
    test::SyntheticServer server;
    host::BufferPool buffers{2, 2, wss::send_capacity};
    test::MemoryNetwork network{server, buffers, clock};
    app::Track track;
    audio::NumericSink sink{24000};
    app::HostSound sound{clock, track, sink};
    diag::Slots slots{};
    diag::Recorder recorder{&slots};
    diag::Journal journal;
    app::VoicePath voice{clock, sound, {3200}, &recorder};
    app::EventLog log;
    std::unique_ptr<app::Link> link;
};
} // namespace

TEST_CASE("one turn gives the time from the end of speech to the first sound") {
    Marked robot{{}};
    REQUIRE(robot.until([&robot] { return robot.link->online(); }));
    const auto pressed = robot.clock.now().us;
    REQUIRE(robot.link->talk());
    robot.say(300);
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    REQUIRE(robot.journal.size() == 1);
    CHECK(robot.at(0, Event::button_received) == pressed);
    Event last = Event::button_received;
    for (const auto event :
         {Event::listen_started, Event::vad_started, Event::first_encode_ready,
          Event::first_uplink_write, Event::vad_ended, Event::first_downlink_accepted,
          Event::first_pcm_submitted, Event::tx_progress, Event::playback_drained}) {
        CHECK(robot.at(0, event) >= robot.at(0, last));
        last = event;
    }
    // The detector holds on for 80 ms, and the clip began up to 20 ms after the press.
    const auto spoken = robot.at(0, Event::vad_ended) - pressed;
    CHECK(spoken >= 370'000);
    CHECK(spoken <= 420'000);
    CHECK(robot.journal[0].outcome == diag::Outcome::ok);
    CHECK_FALSE(robot.journal[0].incomplete);
}

TEST_CASE("speech with a pause still has one end, because the endpoint is known") {
    Marked robot{{}};
    REQUIRE(robot.until([&robot] { return robot.link->online(); }));
    REQUIRE(robot.link->talk());
    robot.say(100);
    robot.until(
        [&robot, start = robot.clock.now().us] { return robot.clock.now().us - start > 250'000; });
    robot.say(100);
    REQUIRE(robot.until([&robot] { return robot.link->state().phase != Phase::capture; }));
    const auto endpoint = robot.clock.now().us;
    robot.say(50); // Noise after it.
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    const auto end = robot.at(0, Event::vad_ended);
    CHECK(end < endpoint);
    CHECK(end > robot.at(0, Event::button_received) + 400'000);
}

TEST_CASE("the user who ends the capture sets the endpoint") {
    test::Plan plan;
    test::TurnPlan patient;
    patient.endpoint_after = 0;
    plan.turns = {patient};
    Marked robot{plan};
    REQUIRE(robot.until([&robot] { return robot.link->online(); }));
    REQUIRE(robot.link->talk());
    const auto wait = [&robot](std::uint64_t us) {
        robot.until(
            [&robot, end = robot.clock.now().us + us] { return robot.clock.now().us >= end; });
    };
    for (int i = 0; i < 2; ++i) {
        robot.say(100);
        wait(300'000);
    }
    const auto endpoint = robot.clock.now().us;
    REQUIRE(robot.link->finish());
    robot.say(50); // Noise after it.
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::idle));
    CHECK(robot.at(0, Event::vad_ended) < endpoint);
}

TEST_CASE("an abort and the turn that the server asks for have their own records") {
    test::Plan plan;
    test::TurnPlan first;
    first.next = "listen";
    plan.turns = {first, {}};
    Marked robot{plan};
    REQUIRE(robot.until([&robot] { return robot.link->online(); }));
    REQUIRE(robot.link->talk());
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.reaches(Phase::capture)); // By itself.
    REQUIRE(robot.reaches(Phase::playing));
    REQUIRE(robot.link->cancel());
    REQUIRE(robot.reaches(Phase::idle));
    REQUIRE(robot.link->talk());
    REQUIRE(robot.link->talk()); // Taken back before it opened.
    robot.until([] { return false; });
    REQUIRE(robot.journal.size() >= 2);
    CHECK(robot.journal[0].outcome == diag::Outcome::ok);
    CHECK(robot.journal[1].origin == diag::Origin::resume);
    CHECK(robot.journal[1].outcome == diag::Outcome::cancelled);
    const auto received = robot.at(1, Event::abort_received);
    CHECK(robot.at(1, Event::abort_output_dropped) >= received);
    CHECK(robot.at(1, Event::abort_turn_fenced) >= received);
    CHECK_FALSE(robot.journal[0].at_us(Event::abort_received).has_value());
    for (std::size_t i = 0; i < robot.journal.size(); ++i) {
        CHECK(robot.journal[i].outcome.has_value());
    }
}

TEST_CASE("the log tells how loud each question was") {
    Marked robot{{}};
    REQUIRE(robot.until([&robot] { return robot.link->online(); }));
    REQUIRE(robot.link->talk());
    robot.say(300);
    REQUIRE(robot.reaches(Phase::playing));
    const auto noted = [&events = robot.log.events](const std::string &name) {
        const auto at =
            std::find_if(events.begin(), events.end(), [&name](const app::Event &event) {
                return event.name == name && event.turn == 1;
            });
        return at == events.end() ? -1 : at->value;
    };
    CHECK(noted("speech_peak") == 5000);
    CHECK(noted("speech_rms") > 1000); // With the silence around it.
    CHECK(noted("speech_rms") < 5000);
    CHECK(noted("speech_clips") == 0);
}
