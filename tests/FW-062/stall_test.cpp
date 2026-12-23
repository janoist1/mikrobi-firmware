#include "sim.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

// FW-072. A late burst waits in the socket while the playback pool is full.
namespace {
constexpr unsigned reply_ms = 1500;

struct Reply {
    std::uint64_t digest = 0, samples = 0, drained_us = 0, most_waiting = 0;
    bool held = false;
};

Setup reply_of(unsigned samples, unsigned down_ms = 20) {
    Setup setup;
    setup.plan.down_ms = down_ms;
    setup.link.down_ms = {{down_ms}, 1};
    setup.plan.turns[0].reply_samples = samples;
    return setup;
}

void start(VirtualSim &sim) {
    REQUIRE(sim.online());
    sim.robot->link().talk();
}

// Nothing arrives for a while once the robot has taken `packets` of the reply.
void stall(VirtualSim &sim, unsigned packets, unsigned ms) {
    REQUIRE(sim.until([&] { return sim.robot->link().counts().packets_down >= packets; }));
    sim.network.stalled = true;
    sim.run(ms);
    sim.network.stalled = false;
}

// Stall the reply until a packet waits for room.
void fill(VirtualSim &sim) {
    start(sim);
    stall(sim, 12, 400);
    REQUIRE(sim.until([&] { return sim.saw("full"); }, 20));
}

Reply play(Setup setup, unsigned at, unsigned ms, std::uint32_t chunk = 1U << 20U) {
    VirtualSim sim(std::move(setup));
    sim.network.chunk = chunk;
    start(sim);
    Reply out;
    if (ms != 0) {
        stall(sim, at, ms);
    }
    REQUIRE(sim.until([&] {
        out.most_waiting = std::max<std::uint64_t>(out.most_waiting, sim.network.waiting());
        return sim.robot->link().counts().completed == 1 || sim.robot->link().counts().broken != 0;
    }));
    const auto &counts = sim.robot->link().counts();
    CHECK(counts.completed == 1);
    CHECK(counts.broken == 0);
    CHECK(counts.cancels == 0);
    CHECK(counts.sessions == 1);
    CHECK(sim.server.violations.empty());
    out.digest = sim.robot->media().played().digest();
    out.samples = sim.robot->media().played().samples();
    for (const auto &event : sim.log.events) {
        if (std::string(event.name) == "drained") {
            out.drained_us = event.at_us;
        }
    }
    out.held = sim.saw("full");
    return out;
}
} // namespace

TEST_CASE("a delivery stall pauses the reply and loses none of it") {
    for (const unsigned down_ms : {20U, 60U}) {
        const auto smooth = play(reply_of(24 * reply_ms + 7, down_ms), 0, 0);
        CHECK(smooth.samples == 24 * reply_ms + 7);
        for (const unsigned at : {3U, 12U}) {
            for (const unsigned ms : {250U, 300U, 400U, 700U}) {
                CAPTURE(down_ms);
                CAPTURE(at);
                CAPTURE(ms);
                const auto late = play(reply_of(24 * reply_ms + 7, down_ms), at, ms);
                // With 60 ms packets in a primed pool, 300 ms of them just fit once it is empty.
                CHECK(late.held == (down_ms == 20 || at == 3 || ms >= 400));
                CHECK(late.samples == smooth.samples);
                CHECK(late.digest == smooth.digest);
                // The pause is the stall less what was buffered, two or three packets here.
                const auto pause_ms = (late.drained_us - smooth.drained_us) / 1000;
                CHECK(pause_ms <= ms + 20);
                CHECK(pause_ms + 3 * down_ms + 20 >= ms);
            }
        }
    }
}

// FW-076. What has arrived plays before the pause, all the rest after it.
TEST_CASE("a pause of seconds at any packet of a reply ends nothing") {
    constexpr unsigned samples = 24 * 1000 + 7; // 50 packets and a padded tail.
    const auto smooth = play(reply_of(samples), 0, 0);
    for (const unsigned at : {1U, 2U, 30U, 51U}) {
        for (const unsigned ms : {500U, 1200U, 3000U, 9900U}) {
            CAPTURE(at);
            CAPTURE(ms);
            VirtualSim sim(reply_of(samples));
            start(sim);
            stall(sim, at, ms);
            CHECK(sim.robot->link().counts().packets_down == at);
            CHECK(sim.robot->media().played().samples() == 480 * std::min(at, 50U));
            REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
            CHECK(sim.robot->link().counts().cancels == 0);
            CHECK(sim.robot->link().counts().sessions == 1);
            CHECK(sim.robot->media().played().samples() == samples);
            CHECK(sim.robot->media().played().digest() == smooth.digest);
            CHECK(sim.server.violations.empty());
        }
    }
}

TEST_CASE("a pause over the limit ends the turn and the next one works") {
    for (const unsigned at : {1U, 2U, 30U}) {
        CAPTURE(at);
        VirtualSim sim(reply_of(24'000));
        start(sim);
        REQUIRE(sim.until([&] { return sim.robot->link().counts().packets_down == at; }));
        sim.network.stalled = true;
        const auto last = sim.clock.now().us;
        REQUIRE(sim.until([&] { return sim.robot->link().counts().cancels == 1; }));
        CHECK(sim.clock.now().us - last >= 9'990'000);
        CHECK(sim.clock.now().us - last <= 10'020'000);
        const auto heard = sim.robot->media().played().samples();
        CHECK(heard == 480 * at);
        sim.network.stalled = false;
        REQUIRE(sim.reaches(Phase::idle));
        const auto &trace = sim.server.trace;
        CHECK(std::find(trace.begin(), trace.end(), "cancel timeout") != trace.end());
        CHECK(sim.robot->media().played().samples() == heard); // Late packets stay silent.
        sim.robot->link().talk();
        REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
        CHECK(sim.robot->media().played().samples() == heard + 24'000);
        CHECK(sim.robot->link().counts().sessions == 1);
        CHECK(sim.server.violations.empty());
    }
}

TEST_CASE("a cancel during a pause mutes in the same call") {
    for (const unsigned at : {1U, 30U}) {
        for (const unsigned ms : {5U, 1200U}) {
            CAPTURE(at);
            CAPTURE(ms);
            VirtualSim sim(reply_of(24'000));
            start(sim);
            REQUIRE(sim.until([&] { return sim.robot->link().counts().packets_down == at; }));
            sim.network.stalled = true;
            sim.run(ms);
            const auto heard = sim.robot->media().played().samples();
            sim.robot->link().cancel();
            CHECK(sim.robot->link().state().phase == Phase::waiting);
            sim.run(200);
            CHECK(sim.robot->media().played().samples() == heard);
            sim.network.stalled = false;
            REQUIRE(sim.reaches(Phase::idle));
            CHECK(sim.robot->media().played().samples() == heard);
            CHECK(sim.robot->link().counts().sessions == 1);
            CHECK(sim.server.violations.empty());
        }
    }
}

TEST_CASE("the size of the reads changes nothing about a burst") {
    const auto whole = play(reply_of(24 * reply_ms), 12, 400);
    const auto pieces = play(reply_of(24 * reply_ms), 12, 400, 100);
    CHECK(whole.digest == pieces.digest);
    CHECK(whole.samples == pieces.samples);
    CHECK(whole.held);
    CHECK(pieces.held);
    CHECK(pieces.most_waiting > 0); // The rest stayed with the transport.
}

TEST_CASE("the end of a stream waits its turn behind a full pool") {
    // Packet, padded tail and media_end all arrive in one read.
    const auto smooth = play(reply_of(24 * 500 + 7), 0, 0);
    const auto late = play(reply_of(24 * 500 + 7), 3, 700);
    CHECK(late.held);
    CHECK(late.samples == 24 * 500 + 7);
    CHECK(late.digest == smooth.digest);
}

TEST_CASE("a local cancel behind a full pool mutes at once and reads on") {
    VirtualSim sim(reply_of(240'000));
    fill(sim);
    const auto rendered = sim.robot->media().played().samples();
    const auto detected = sim.clock.now().us;
    sim.robot->link().cancel();
    CHECK(sim.robot->link().state().phase == Phase::waiting);
    // The answer of the server is behind everything that waited.
    REQUIRE(sim.reaches(Phase::idle));
    CHECK(sim.clock.now().us - detected <= 20'000);
    CHECK(sim.robot->media().played().samples() == rendered);
    CHECK(sim.robot->link().counts().sessions == 1);
    sim.server.plan.turns[0].reply_samples = 12'000;
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    CHECK(sim.server.violations.empty());
}

TEST_CASE("a cancel by the server fences as soon as it is read") {
    // Whole, the cancel comes in one read with the 20 late packets. In pieces, it stays with the
    // transport behind them. The empty pool takes 12, so 8 of 20 ms are ahead.
    for (const bool whole : {true, false}) {
        CAPTURE(whole);
        VirtualSim sim(reply_of(240'000));
        sim.network.chunk = whole ? 1U << 20U : 100U;
        start(sim);
        REQUIRE(sim.until([&] { return sim.robot->link().counts().packets_down >= 12; }));
        sim.network.stalled = true;
        sim.run(400);
        sim.server.cancel_turn();
        sim.pass();
        sim.network.stalled = false;
        const auto landed = sim.clock.now().us;
        REQUIRE(sim.until([&] { return sim.robot->link().counts().peer_cancels == 1; }, 1000));
        CHECK(sim.saw("full"));
        const auto waited = sim.clock.now().us - landed;
        CHECK(waited <= (whole ? 2'000 : 180'000));
        CHECK(waited >= (whole ? 0 : 100'000));
        const auto rendered = sim.robot->media().played().samples();
        sim.run(50);
        CHECK(sim.robot->media().played().samples() == rendered);
        CHECK(sim.server.trace.back() == "cancelled stream=2");
        CHECK(sim.server.violations.empty());
        CHECK(sim.robot->link().counts().sessions == 1);
        CHECK(sim.robot->link().counts().aborts == 0);
    }
}

TEST_CASE("a packet that can never be taken does not wait for room") {
    auto setup = reply_of(240'000);
    setup.plan.turns[0].floods = true;
    SUBCASE("a gap") {
        setup.plan.turns[0].gap_after = 12;
        VirtualSim sim(setup);
        start(sim);
        REQUIRE(sim.until([&] { return sim.robot->link().counts().cancels == 1; }));
        CHECK_FALSE(sim.saw("full"));
        CHECK(sim.robot->link().counts().packets_down == 12);
        REQUIRE(sim.reaches(Phase::idle));
        const auto &trace = sim.server.trace;
        CHECK(std::find(trace.begin(), trace.end(), "cancel media_gap") != trace.end());
    }
    SUBCASE("invalid Opus") {
        setup.plan.turns[0].bad_after = 12;
        VirtualSim sim(setup);
        start(sim);
        REQUIRE(sim.until([&] { return sim.robot->link().counts().last_close == 1002; }));
        CHECK_FALSE(sim.saw("full"));
        CHECK(sim.robot->link().counts().packets_down == 12);
    }
}

TEST_CASE("a lost connection behind a full pool is noticed and replaced") {
    VirtualSim sim(reply_of(240'000));
    fill(sim);
    sim.network.lose();
    REQUIRE(sim.until([&] { return !sim.robot->link().online(); }, 400));
    REQUIRE(sim.online());
    CHECK(sim.robot->link().counts().sessions == 2);
}

TEST_CASE("a failed write behind a full pool keeps the verdict of the server") {
    const std::string policy =
        R"({"type":"error","v":1,"sid":"session-1","code":"policy","fatal":true})";
    const std::string overload = R"({"type":"error","v":1,"sid":"session-1","code":"overload",)"
                                 R"("fatal":true,"retry_ms":20000})";
    const std::string revoked{"\x88\x02\x03\xf0", 4};
    struct Case {
        std::string text, close;
        bool denied{};
    };
    for (const auto &item :
         {Case{policy, revoked, true}, Case{{}, revoked, true}, Case{overload, {}, false}}) {
        // The write fails while packet 21 is held. If that is the last one, the end of the stream
        // comes next. Its count cannot match any more, but that is no fault of the server.
        for (const unsigned packets : {21U, 25U}) {
            CAPTURE(item.text);
            CAPTURE(packets);
            VirtualSim sim(reply_of(480 * packets));
            start(sim);
            REQUIRE(sim.until([&] { return sim.robot->link().counts().packets_down >= 3; }));
            sim.network.stalled = true;
            sim.run(700);
            if (!item.text.empty()) {
                sim.server.send_text(item.text);
            }
            sim.server.output += item.close;
            sim.pass();
            sim.network.stalled = false;
            sim.network.deaf = true;
            REQUIRE(sim.until([&] { return !sim.robot->link().online(); }, 400));
            REQUIRE(sim.saw("full"));
            REQUIRE(sim.robot->link().counts().packets_down == 20);
            sim.network.deaf = false;
            sim.run(19'000);
            CHECK((sim.robot->outcome() == app::Outcome::denied) == item.denied);
            CHECK(sim.network.connects == 1);
            CHECK(sim.robot->link().counts().broken == 1);
            if (!item.denied) {
                CHECK(sim.online());
            }
        }
    }
}

TEST_CASE("the budget of a fault behind waiting packets starts when it is found") {
    auto setup = reply_of(240'000);
    setup.plan.turns[0].gap_after = 31; // The last of the late packets.
    VirtualSim sim(setup);
    start(sim);
    stall(sim, 12, 400);
    const auto landed = sim.clock.now().us;
    REQUIRE(sim.until([&] { return sim.robot->link().counts().cancels == 1; }));
    CHECK(sim.saw("full"));
    CHECK(sim.clock.now().us - landed >= 100'000);
    REQUIRE(sim.reaches(Phase::idle));
    CHECK(sim.robot->link().counts().aborts == 0);
    CHECK(sim.robot->link().counts().sessions == 1);
}

TEST_CASE("late polls are no relief for a flooded robot") {
    for (const unsigned down_ms : {20U, 60U}) {
        for (const std::uint32_t chunk : {1U << 20U, 20U}) { // The rest of a packet comes later.
            CAPTURE(down_ms);
            CAPTURE(chunk);
            auto setup = reply_of(2'400'000, down_ms);
            setup.plan.turns[0].floods = true;
            VirtualSim sim(setup);
            sim.network.chunk = chunk;
            start(sim);
            REQUIRE(sim.until([&] { return sim.saw("full"); }));
            const auto full = sim.clock.now().us;
            // The owner comes late once, and then twice in a row.
            while (sim.robot->link().counts().cancels == 0) {
                for (const unsigned late : {1U, 2U}) {
                    sim.run(80);
                    for (unsigned i = 0; i < late; ++i) {
                        sim.clock.advance(110'000);
                        sim.pass();
                    }
                }
                REQUIRE(sim.clock.now().us - full <= 1'500'000);
            }
        }
    }
}

TEST_CASE("a server that never paces is cancelled for backpressure after one second") {
    auto setup = reply_of(2'400'000);
    setup.plan.turns[0].floods = true;
    VirtualSim sim(setup);
    start(sim);
    REQUIRE(sim.until([&] { return sim.saw("full"); }));
    const auto full = sim.clock.now().us;
    REQUIRE(sim.until([&] { return sim.robot->link().counts().cancels == 1; }, 2000));
    CHECK(sim.clock.now().us - full >= 990'000);
    CHECK(sim.clock.now().us - full <= 1'020'000);
    CHECK(sim.robot->link().counts().packets_down <= 12 + 52);
    REQUIRE(sim.until([&] { return sim.robot->link().state().phase == Phase::idle; }, 1500));
    const auto &trace = sim.server.trace;
    CHECK(std::find(trace.begin(), trace.end(), "cancel backpressure") != trace.end());
    CHECK(sim.robot->link().counts().broken == 1);
}
