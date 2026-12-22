#include "sim.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

namespace {
constexpr std::uint64_t audio_free_digest = 14695981039346656037ULL; // FNV-1a of nothing.

template <class Simulation> void check_two_turns(const Simulation &sim) {
    CHECK(sim.robot->outcome() == app::Outcome::completed);
    CHECK(sim.server.violations == std::vector<std::string>{});
    CHECK(sim.server.trace ==
          std::vector<std::string>{"hello up=20 down=20 resume=none fresh",
                                   "listen_open button auto", "upload server packets=25",
                                   "drained played=12000", "wake button", "listen_open wake auto",
                                   "upload server packets=25", "drained played=12000",
                                   "goodbye shutdown", "close 1000", "disconnected"});
    const auto &counts = sim.robot->link().counts();
    CHECK(counts.completed == 2);
    CHECK(counts.uploads == 2);
    CHECK(counts.scripted_wakes == 1);
    CHECK(counts.aborts == 0);
    CHECK(sim.robot->media().played().samples() == 24000);
    CHECK(sim.robot->media().played().digest() != audio_free_digest);
    CHECK(sim.server.upload_peak() > 0.1);
}
} // namespace

TEST_CASE("two turns replay with identical events and samples in virtual time") {
    const auto replay = [] {
        VirtualSim sim(Setup{{}, two_turns});
        REQUIRE(sim.finish());
        check_two_turns(sim);
        const auto &log = sim.log.events;
        std::vector<std::uint64_t> times(log.size());
        std::transform(log.begin(), log.end(), times.begin(),
                       [](const app::Event &event) { return event.at_us; });
        return std::tuple(sim.events(), times, sim.robot->media().played().digest(),
                          sim.sink.frames_seen, sim.server.upload_digest());
    };
    CHECK(replay() == replay());
}

TEST_CASE("two turns complete in real time with the samples of virtual time") {
    const auto virtual_run = [] {
        VirtualSim sim(Setup{{}, two_turns});
        REQUIRE(sim.finish());
        return std::pair(sim.events(), sim.robot->media().played().digest());
    }();
    for (int i = 0; i < 2; ++i) {
        RealSim sim(Setup{{}, two_turns});
        REQUIRE(sim.finish());
        check_two_turns(sim);
        CHECK(sim.events() == virtual_run.first);
        CHECK(sim.robot->media().played().digest() == virtual_run.second);
    }
}

TEST_CASE("a scripted wake is labeled and carries no detector evidence") {
    VirtualSim sim(Setup{{}, "wait online\nwake tone\nwait playing\nwait idle\n"});
    REQUIRE(sim.finish());
    CHECK(sim.saw("wake_scripted"));
    CHECK(sim.server.trace.at(1) == "wake button");
    CHECK(sim.robot->link().counts().scripted_wakes == 1);
}

TEST_CASE("a greeting plays without a capture") {
    Setup setup{{}, "wait online\ngreet\nwait playing\nwait idle\n"};
    VirtualSim sim(setup);
    REQUIRE(sim.finish());
    CHECK(sim.server.violations.empty());
    CHECK(sim.robot->link().counts().uploads == 0);
    CHECK(sim.robot->media().played().samples() == 12000);
}

TEST_CASE("frame durations mix per direction and end tails are padded exactly") {
    for (const unsigned up : {20U, 40U, 60U}) {
        for (const unsigned down : {20U, 40U, 60U}) {
            CAPTURE(up);
            CAPTURE(down);
            Setup setup{{},
                        "wait online\ntalk tone\nwait listening\nsleep 331\nfinish\n"
                        "wait playing\nwait idle\n"};
            setup.plan.up_ms = up;
            setup.plan.down_ms = down;
            setup.plan.turns[0].endpoint_after = 0;
            setup.plan.turns[0].reply_samples = 10007;
            setup.link.up_ms = {{20, 40, 60}, 3};
            setup.link.down_ms = {{20, 40, 60}, 3};
            VirtualSim sim(setup);
            REQUIRE(sim.finish());
            CHECK(sim.robot->outcome() == app::Outcome::completed);
            CHECK(sim.server.violations == std::vector<std::string>{});
            CHECK(sim.robot->media().played().samples() == 10007);
            CHECK(sim.saw("listen_stop"));
        }
    }
}

TEST_CASE("the advice to listen opens the next capture behind the acoustic tail") {
    Setup setup;
    setup.plan.turns[0].next = "listen";
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    const auto drained = sim.clock.now().us;
    REQUIRE(sim.reaches(Phase::capture));
    CHECK(sim.clock.now().us - drained >= 200'000);
    CHECK(sim.clock.now().us - drained < 400'000);
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 2; }));
    CHECK(sim.server.trace.at(4) == "listen_open resume auto");
    CHECK(sim.server.violations.empty());
}

TEST_CASE("a filler and the answer drain one after the other") {
    Setup setup{{}, "wait online\ntalk tone\nwait playing\nwait idle\n"};
    setup.plan.turns[0].filler = true;
    VirtualSim sim(setup);
    REQUIRE(sim.finish());
    CHECK(sim.server.violations.empty());
    CHECK(sim.robot->media().played().samples() == 4800 + 12000);
}

TEST_CASE("cancel mutes a reply at once and settles before the next turn") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.run(300);
    sim.robot->link().cancel();
    const auto rendered = sim.sink.frames_seen;
    CHECK(sim.robot->link().state().phase == Phase::waiting);
    REQUIRE(sim.reaches(Phase::idle));
    sim.run(200);
    CHECK(sim.sink.frames_seen == rendered);
    CHECK(sim.server.settled() == 1);
    CHECK(sim.robot->link().counts().settled_cancels == 1);
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    CHECK(sim.server.violations == std::vector<std::string>{});
    CHECK(sim.robot->link().counts().aborts == 0);
}

TEST_CASE("a press or a wake during the settlement of a cancel starts the next turn") {
    for (const bool wake : {false, true}) {
        CAPTURE(wake);
        Setup setup;
        setup.plan.turns[0].reply_samples = 240'000;
        setup.plan.turns.push_back({});
        VirtualSim sim(setup);
        REQUIRE(sim.online());
        sim.robot->link().talk();
        REQUIRE(sim.reaches(Phase::playing));
        sim.robot->link().cancel();
        REQUIRE(sim.robot->link().state().phase == Phase::waiting);
        if (wake) {
            CHECK(sim.robot->link().wake(session::Detector::button, false));
        } else {
            sim.robot->link().talk();
        }
        CHECK(sim.robot->link().state().phase == Phase::waiting);
        REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
        CHECK(sim.robot->link().state().turn == 2);
        CHECK(sim.server.violations == std::vector<std::string>{});
    }
}

TEST_CASE("a press during the settlement of a cancel can be taken back") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.robot->link().cancel();
    sim.robot->link().talk();
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::idle));
    sim.run(500);
    CHECK(sim.robot->link().state().phase == Phase::idle);
    CHECK(sim.robot->link().state().turn == 1);
}

TEST_CASE("a wake during a turn has no effect") {
    VirtualSim sim(Setup{});
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    CHECK_FALSE(sim.robot->link().wake(session::Detector::button, false));
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    sim.run(500);
    CHECK(sim.robot->link().counts().scripted_wakes == 0);
}

TEST_CASE("cancel while listening withdraws the upload") {
    Setup setup;
    setup.plan.turns[0].endpoint_after = 0;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::capture));
    sim.run(200);
    sim.robot->link().cancel();
    REQUIRE(sim.reaches(Phase::idle));
    CHECK(sim.server.violations.empty());
    CHECK(sim.robot->link().online());
}

TEST_CASE("crossing cancels settle on both sides") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    setup.plan.turns[0].cancel_after = 20;
    setup.plan.turns.push_back({});
    // Try every phase of the exchange around the moment at which the server decides.
    for (int offset = -6; offset <= 6; ++offset) {
        CAPTURE(offset);
        VirtualSim sim(setup);
        REQUIRE(sim.online());
        sim.robot->link().talk();
        REQUIRE(sim.until([&] { return sim.robot->link().counts().packets_down == 19; }));
        sim.run(static_cast<std::uint64_t>(20 + offset));
        sim.robot->link().cancel();
        REQUIRE(sim.reaches(Phase::idle));
        sim.run(50);
        sim.robot->link().talk();
        REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
        CHECK(sim.server.violations == std::vector<std::string>{});
        CHECK(sim.robot->link().counts().aborts == 0);
    }
}

TEST_CASE("a cancel by the server mutes and is answered") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    setup.plan.turns[0].cancel_after = 20;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().peer_cancels == 1; }));
    sim.run(50);
    CHECK(sim.server.trace.back() == "cancelled stream=2");
    CHECK(sim.server.violations.empty());
    CHECK(sim.robot->link().state().phase == Phase::idle);
    CHECK(sim.robot->link().online());
}

TEST_CASE("a cancel by the server withdraws uploads that still wait for the writer") {
    Setup setup;
    setup.plan.turns[0].endpoint_after = 0;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::capture));
    sim.run(100);
    sim.network.blocked = true;
    sim.run(70);
    sim.server.cancel_turn();
    sim.run(5);
    CHECK(sim.robot->link().counts().peer_cancels == 1);
    sim.network.blocked = false;
    sim.run(100);
    CHECK(sim.server.trace.back() == "cancelled stream=0");
    CHECK(sim.robot->link().counts().aborts == 0);
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    CHECK(sim.robot->link().counts().sessions == 1);
    CHECK(sim.server.violations == std::vector<std::string>{});
}

TEST_CASE("a media gap cancels the turn and keeps the session") {
    Setup setup;
    setup.plan.turns[0].gap_after = 5;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().settled_cancels == 1; }));
    CHECK(sim.server.trace.back() == "cancel media_gap");
    CHECK(sim.robot->link().counts().sessions == 1);
    CHECK(sim.robot->link().online());
}
