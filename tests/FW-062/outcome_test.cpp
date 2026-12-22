#include "sim.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

// What a run reports about its turns, its steps and the first sound.

TEST_CASE("a turn counts by its outcome and only ok is completed") {
    using Counts = app::Link::Counts;
    struct Case {
        const char *outcome;
        const char *event;
        std::uint32_t Counts::*count;
    };
    for (const auto &item :
         {Case{"failed", "turn_failed", &Counts::failed}, Case{"busy", "turn_busy", &Counts::busy},
          Case{"expired", "turn_expired", &Counts::expired},
          Case{"empty", "turn_empty", &Counts::empty}}) {
        CAPTURE(item.outcome);
        Setup setup{{}, "wait online\ntalk tone\nwait listening\nwait idle\n"};
        setup.plan.turns[0].outcome = item.outcome;
        VirtualSim sim(setup);
        REQUIRE(sim.finish());
        const auto &counts = sim.robot->link().counts();
        CHECK(counts.*item.count == 1);
        CHECK(counts.completed == 0);
        CHECK(counts.broken == 0);
        CHECK(sim.saw(item.event));
        CHECK_FALSE(sim.saw("turn_ok"));
        CHECK(sim.server.violations == std::vector<std::string>{});
    }
}

TEST_CASE("a turn that ends without an outcome is broken unless the user ended it") {
    struct Case {
        const char *script;
        unsigned gap_after, cancel_after;
        std::uint32_t broken;
    };
    const char *const listen = "wait online\ntalk tone\nwait playing\nwait idle\n";
    for (const auto &item :
         {Case{"wait online\ntalk tone\nwait playing\ndrop\nwait idle\n", 0, 0, 1},
          Case{listen, 5, 0, 1}, Case{listen, 0, 20, 1},
          Case{"wait online\ntalk tone\nwait playing\ncancel\nwait idle\n", 0, 0, 0},
          Case{"wait online\ntalk tone\nwait playing\nquit\n", 0, 0, 0}}) {
        CAPTURE(item.script);
        CAPTURE(item.gap_after);
        Setup setup{{}, item.script};
        setup.plan.turns[0].reply_samples = 48'000;
        setup.plan.turns[0].gap_after = item.gap_after;
        setup.plan.turns[0].cancel_after = item.cancel_after;
        VirtualSim sim(setup);
        REQUIRE(sim.finish());
        CHECK(sim.robot->outcome() == app::Outcome::completed);
        CHECK(sim.robot->link().counts().completed == 0);
        CHECK(sim.robot->link().counts().broken == item.broken);
    }
}

TEST_CASE("crossed cancels leave a turn that the user ended unbroken") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.network.down_us = 50'000;
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.server.cancel_turn();
    sim.robot->link().cancel();
    REQUIRE(sim.reaches(Phase::idle));
    sim.run(100);
    CHECK(sim.robot->link().counts().broken == 0);
}

TEST_CASE("steps without effect are counted and named") {
    Setup offline{{}, "talk\nwake\ngreet\nfinish\ncancel\ndrop\nquit\n"};
    VirtualSim nothing(offline);
    REQUIRE(nothing.finish());
    CHECK(nothing.robot->steps_done() == 7);
    CHECK(nothing.robot->steps_ignored() == 6);
    CHECK(nothing.last("step_ignored") == 6);
    CHECK_FALSE(nothing.saw("talk"));

    VirtualSim turn(Setup{{},
                          "wait online\ntalk\nwait listening\nwake\nfinish\nwait playing\n"
                          "cancel\nwait idle\n"});
    REQUIRE(turn.finish());
    CHECK(turn.robot->steps_ignored() == 1); // The wake during a turn.
    CHECK(turn.last("step_ignored") == 4);
}

TEST_CASE("a reply that is complete before it sounds is still heard") {
    for (const unsigned down_ms : {20U, 60U}) {
        for (const unsigned samples : {1U, 240U, 480U, 960U, 1440U}) {
            CAPTURE(down_ms);
            CAPTURE(samples);
            Setup setup{{},
                        "wait online\ntalk tone\nwait playing 5000\nwait idle\n"
                        "talk tone\nsleep 3000\nwait playing 0\n"};
            setup.plan.down_ms = down_ms;
            setup.plan.turns[0].reply_samples = samples;
            VirtualSim sim(setup);
            REQUIRE(sim.finish());
            CHECK(sim.robot->outcome() == app::Outcome::completed);
            CHECK(sim.robot->link().counts().sounded == 2);
            CHECK(sim.robot->link().counts().completed == 2);
            const auto &log = sim.log.events;
            CHECK(std::count_if(log.begin(), log.end(), [](const app::Event &event) {
                      return std::string(event.name) == "play";
                  }) == 2);
        }
    }
}

TEST_CASE("waiting for a reply never takes an earlier one") {
    // The second turn never replies. It follows a press or the advice to listen.
    struct Case {
        const char *next;
        const char *script;
    };
    for (const auto &item :
         {Case{"idle", "wait online\ntalk tone\nsleep 3000\ntalk tone\nwait playing 3000\n"},
          Case{"listen", "wait online\ntalk tone\nwait playing\nwait idle\nwait playing 3000\n"},
          Case{"listen", "wait online\ntalk tone\nsleep 1500\nwait idle\nwait playing 3000\n"}}) {
        CAPTURE(item.script);
        Setup setup{{}, item.script};
        setup.plan.turns[0].next = item.next;
        setup.plan.turns.push_back({});
        setup.plan.turns[1].stalls = true;
        VirtualSim sim(setup);
        REQUIRE(sim.finish());
        CHECK(sim.robot->outcome() == app::Outcome::timed_out);
    }
}

TEST_CASE("the first reply of a new session is heard although its stream number returns") {
    VirtualSim sim(Setup{{},
                         "wait online\ntalk tone\nwait playing\ndrop\nwait online\n"
                         "talk tone\nwait playing 5000\nwait idle\n"});
    REQUIRE(sim.finish());
    CHECK(sim.robot->outcome() == app::Outcome::completed);
    CHECK(sim.robot->link().counts().sounded == 2);
}

TEST_CASE("speech after a press is uploaded although the last cancel still settles") {
    for (const unsigned settle_ms : {50U, 150U, 400U, 700U}) {
        for (const bool heard : {false, true}) {
            CAPTURE(settle_ms);
            CAPTURE(heard);
            Setup setup;
            setup.plan.turns[0].stalls = !heard;
            setup.plan.turns[0].reply_samples = 240'000;
            setup.plan.turns.push_back({});
            VirtualSim sim(setup);
            REQUIRE(sim.online());
            sim.robot->link().talk();
            REQUIRE(sim.reaches(heard ? Phase::playing : Phase::thinking));
            sim.run(300);
            sim.network.down_us = std::uint64_t{1000} * settle_ms;
            sim.robot->link().cancel();
            sim.robot->link().talk();
            REQUIRE(sim.robot->link().state().phase == Phase::waiting);
            REQUIRE(sim.reaches(Phase::capture));
            // After a reply the first 220 ms still carry its echo. The history reaches 500 ms.
            const auto echo_ms = heard ? 220U : 0U;
            const auto kept_ms = settle_ms > echo_ms ? std::min(settle_ms - echo_ms, 500U) : 0U;
            CHECK(sim.last("listen_open") >= std::int64_t{16} * kept_ms - 160);
            CHECK(sim.last("listen_open") <= std::int64_t{16} * kept_ms + 320);
            sim.network.down_us = 0;
            REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
            CHECK(sim.server.violations == std::vector<std::string>{});
        }
    }
}
