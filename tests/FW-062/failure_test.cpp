#include "sim.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

TEST_CASE("a lost connection mutes, reconnects and resumes the settled turn") {
    Setup setup;
    setup.plan.turns[0] = {};
    setup.plan.turns.push_back({});
    setup.plan.turns[1].reply_samples = 240'000;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.run(100);
    const auto rendered = sim.sink.frames_seen;
    sim.network.lose();
    REQUIRE(sim.until([&] { return !sim.robot->link().online(); }, 100));
    REQUIRE(sim.online());
    CHECK(sim.sink.frames_seen <= rendered + 2 * 240);
    CHECK(sim.robot->link().counts().resumed == 1);
    // Turn 1 was settled, turn 2 was not.
    CHECK(sim.server.trace.back() == "hello up=20 down=20 resume=1 context");
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 2; }));
    CHECK(sim.server.violations == std::vector<std::string>{});
}

TEST_CASE("a blocked writer ends the session within the abort budget of a cancel") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.run(100);
    sim.network.blocked = true;
    const auto detected = sim.clock.now().us;
    sim.robot->link().cancel();
    const auto rendered = sim.sink.frames_seen;
    REQUIRE(sim.until([&] { return !sim.robot->link().online(); }, 200));
    CHECK(sim.clock.now().us - detected <= 100'000);
    CHECK(sim.sink.frames_seen == rendered);
    sim.network.blocked = false;
    REQUIRE(sim.online());
    CHECK(sim.robot->link().counts().sessions == 2);
}

TEST_CASE("a server that never settles a cancel loses the session after one second") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    setup.plan.turns[0].settles = false;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    const auto detected = sim.clock.now().us;
    sim.robot->link().cancel();
    REQUIRE(sim.until([&] { return !sim.robot->link().online(); }, 2000));
    CHECK(sim.clock.now().us - detected >= 1'000'000);
    CHECK(sim.clock.now().us - detected <= 1'030'000);
}

TEST_CASE("one byte writes and reads change nothing but the pace") {
    Setup setup{{}, "wait online\ntalk tone\nwait idle\n"};
    setup.plan.turns[0].endpoint_after = 5;
    VirtualSim sim(setup);
    sim.network.chunk = 64;
    REQUIRE(sim.finish());
    CHECK(sim.server.violations == std::vector<std::string>{});
    CHECK(sim.robot->link().counts().aborts == 0);
}

TEST_CASE("cancelling an unseen opener starts a new session instead of reusing its identifiers") {
    VirtualSim sim(Setup{});
    REQUIRE(sim.online());
    sim.network.blocked = true;
    sim.robot->link().talk();
    for (int i = 0; i < 3 && sim.robot->link().state().phase != Phase::capture; ++i) {
        sim.robot->poll();
    }
    REQUIRE(sim.robot->link().state().phase == Phase::capture);
    sim.robot->link().cancel();
    CHECK_FALSE(sim.robot->link().online());
    sim.network.blocked = false;
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    CHECK(sim.server.violations == std::vector<std::string>{});
}

TEST_CASE("a wake withdrawn together with its upload counts as one withdrawal") {
    VirtualSim sim(Setup{});
    REQUIRE(sim.online());
    REQUIRE(sim.until([&] { return !sim.server.tools.empty(); })); // Nothing else is on its way.
    sim.network.blocked = true;
    REQUIRE(sim.robot->link().wake(session::Detector::button, false));
    for (int i = 0; i < 3 && sim.robot->link().state().phase != Phase::capture; ++i) {
        sim.robot->poll();
    }
    REQUIRE(sim.robot->link().state().phase == Phase::capture);
    sim.robot->link().cancel();
    CHECK(sim.robot->link().counts().withdrawn_opens == 1);
    sim.network.blocked = false;
    REQUIRE(sim.online());
}

TEST_CASE("a press that is taken back before the capture opens leaves no trace") {
    VirtualSim sim(Setup{});
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.robot->link().state().phase == Phase::queued);
    sim.robot->link().talk();
    CHECK(sim.robot->link().state().phase == Phase::idle);
    sim.run(100);
    CHECK(sim.server.trace.size() == 1);
    CHECK(sim.robot->link().online());
}

TEST_CASE("an impossible endpoint ends the session and the next one works") {
    Setup setup;
    setup.plan.turns[0].bad_endpoint = true;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return !sim.robot->link().online(); }));
    CHECK(sim.robot->link().counts().last_close == 1002);
    REQUIRE(sim.online());
    CHECK(std::count(sim.server.trace.begin(), sim.server.trace.end(), "close 1002") == 1);
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
}

TEST_CASE("a broken or fatal message ends the session, only a refusal denies the server") {
    struct Case {
        const char *text;
        bool denied;
        const char *close;
    };
    for (const auto &item :
         {Case{R"({"type":"turn_end")", false, "close 1002"},
          Case{R"({"type":"turn_end","v":2,"sid":"session-1"})", true, "close 1002"},
          Case{R"({"type":"error","v":1,"sid":"session-1","code":"invalid_media","fatal":true})",
               false, "close 1002"},
          Case{R"({"type":"error","v":1,"sid":"session-1","code":"policy","fatal":true})", true,
               "close 1008"},
          Case{R"({"type":"error","v":1,"sid":"session-1","code":"unsupported_profile",)"
               R"("fatal":true})",
               true, "close 1002"}}) {
        CAPTURE(item.text);
        VirtualSim sim(Setup{});
        REQUIRE(sim.online());
        sim.server.send_text(item.text);
        REQUIRE(sim.until([&] { return !sim.robot->link().online(); }, 100));
        sim.run(5000);
        CHECK(sim.server.trace.at(1) == item.close);
        CHECK("close " + std::to_string(sim.robot->link().counts().last_close) == item.close);
        CHECK((sim.robot->outcome() == app::Outcome::denied) == item.denied);
        CHECK(sim.robot->link().online() == !item.denied);
        CHECK(sim.robot->link().counts().sessions == (item.denied ? 1 : 2));
    }
}

TEST_CASE("bad encoding and size cost the session but never the server") {
    // The robot finds the fault, or the server closes for one that it found.
    std::string encoding("\x81\x02\xc1\x80", 4), size("\x81\x7e\x20\x01", 4);
    const std::string closes[]{{"\x88\x02\x03\xef", 4}, {"\x88\x02\x03\xf1", 4}};
    for (const auto &fault : {encoding, size, closes[0], closes[1]}) {
        CAPTURE(static_cast<int>(fault.back()));
        Setup setup;
        VirtualSim sim(setup);
        std::uint64_t window_us = 1'000'000;
        for (int i = 0; i < 6; ++i) {
            REQUIRE(sim.until([&] { return sim.robot->link().online(); }, 40'000));
            sim.server.output += fault;
            REQUIRE(sim.until([&] { return !sim.robot->link().online(); }, 100));
            const auto lost_us = sim.clock.now().us;
            const auto connects = sim.network.connects;
            REQUIRE(sim.until([&] { return sim.network.connects > connects; }, 40'000));
            const auto waited_us = sim.clock.now().us - lost_us;
            CHECK(waited_us + 5'000 >= window_us / 2);
            CHECK(waited_us <= window_us + 5'000);
            window_us = std::min<std::uint64_t>(30'000'000, window_us * 2);
        }
        REQUIRE(sim.online());
        sim.robot->link().talk();
        REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    }
}

TEST_CASE("speech lost behind a slow writer is shown and reported before the cancel") {
    Setup setup;
    setup.plan.turns[0].endpoint_after = 0;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::capture));
    sim.run(100);
    // The socket still takes bytes, but fewer than the microphone delivers.
    sim.network.chunk = 1;
    REQUIRE(sim.until([&] { return sim.robot->link().counts().speech_lost == 1; }));
    CHECK(sim.robot->expression() == app::Expression::error);
    CHECK(sim.saw("eyes_error"));
    CHECK_FALSE(sim.saw("error")); // That name is an error of the server.
    sim.network.chunk = 1U << 20U;
    REQUIRE(sim.reaches(Phase::idle));
    const auto &trace = sim.server.trace;
    REQUIRE(trace.size() >= 2);
    CHECK(trace.at(trace.size() - 2) == "error retry_capture");
    CHECK(trace.back() == "cancel backpressure");
    CHECK(sim.robot->link().counts().sessions == 1);
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    CHECK(sim.server.violations == std::vector<std::string>{});
}

TEST_CASE("every refused negotiation ends the run without a hang") {
    using Greeting = Plan::Greeting;
    struct Case {
        Greeting greeting;
        app::Outcome outcome;
        std::uint64_t within_ms;
    };
    for (const auto &item : {Case{Greeting::no_upgrade, app::Outcome::denied, 1000},
                             Case{Greeting::policy, app::Outcome::denied, 1000},
                             Case{Greeting::unknown_profile, app::Outcome::denied, 1000},
                             Case{Greeting::broken, app::Outcome::timed_out, 4000},
                             Case{Greeting::silent, app::Outcome::timed_out, 4000},
                             Case{Greeting::overload, app::Outcome::timed_out, 4000}}) {
        CAPTURE(static_cast<int>(item.greeting));
        Setup setup{{}, "wait online 3000\n"};
        setup.plan.greeting = item.greeting;
        VirtualSim sim(setup);
        REQUIRE(sim.finish(item.within_ms));
        CHECK(sim.robot->outcome() == item.outcome);
        CHECK(sim.robot->link().counts().sessions == 0);
    }
}

TEST_CASE("an overloaded server gets the pause that it asked for") {
    Setup setup;
    setup.plan.greeting = Plan::Greeting::overload;
    VirtualSim sim(setup);
    REQUIRE(sim.until([&] { return !sim.server.trace.empty(); }, 1000)); // The close it was sent.
    sim.run(1900);
    CHECK(sim.network.connects == 1);
    sim.server.plan.greeting = Plan::Greeting::accept;
    CHECK(sim.online());
}

TEST_CASE("quitting while a reply plays cancels, says goodbye and closes") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.robot->quit();
    REQUIRE(sim.finish(700));
    const auto &trace = sim.server.trace;
    CHECK(std::find(trace.begin(), trace.end(), "cancel shutdown") != trace.end());
    CHECK(std::find(trace.begin(), trace.end(), "goodbye shutdown") != trace.end());
}

TEST_CASE("quitting on a dead connection still closes") {
    VirtualSim sim(Setup{});
    REQUIRE(sim.online());
    sim.network.blocked = true;
    sim.robot->quit();
    CHECK(sim.finish(700));
}

TEST_CASE("quitting does not wait for a server that never closes") {
    Setup setup;
    setup.plan.answers_close = false;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->quit();
    CHECK(sim.finish(700));
    CHECK(sim.server.trace.at(1) == "goodbye shutdown");
}

TEST_CASE("a turn without a reply times out on its own") {
    Setup setup;
    setup.plan.turns[0].stalls = true;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::thinking));
    const auto asked = sim.clock.now().us;
    REQUIRE(sim.until([&] { return sim.robot->link().counts().cancels == 1; }, 40'000));
    CHECK(sim.clock.now().us - asked >= 29'990'000);
    CHECK(sim.clock.now().us - asked <= 30'010'000);
    sim.run(100);
    CHECK(sim.server.trace.back() == "cancel timeout");
    CHECK(sim.robot->link().online());
}

TEST_CASE("a reply that opens and never sounds shares the thirty seconds of its turn") {
    Setup setup;
    setup.plan.turns[0].stalls = true;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::thinking));
    const auto asked = sim.clock.now().us;
    sim.run(20'000);
    sim.server.begin_silent_reply();
    REQUIRE(sim.reaches(Phase::buffering));
    REQUIRE(sim.until([&] { return sim.robot->link().counts().cancels == 1; }, 20'000));
    CHECK(sim.clock.now().us - asked <= 30'010'000);
}

TEST_CASE("a capture without an endpoint ends at thirty seconds") {
    Setup setup;
    setup.plan.turns[0].endpoint_after = 0;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::capture));
    REQUIRE(sim.until([&] { return sim.saw("listen_stop"); }, 31'000));
    sim.run(20);
    CHECK(sim.server.upload_samples() <= 480'000);
    CHECK(sim.server.upload_samples() >= 470'000);
    CHECK(std::find(sim.server.trace.begin(), sim.server.trace.end(), "listen_close limit") !=
          sim.server.trace.end());
}
