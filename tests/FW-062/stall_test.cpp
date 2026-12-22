#include "sim.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

// FW-072. A late burst waits in the socket while the playback pool is full.
namespace {
constexpr unsigned reply_ms = 1500;

struct Reply {
    std::uint64_t digest = 0, samples = 0, drained_us = 0, most_waiting = 0;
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

TEST_CASE("the size of the reads changes nothing about a burst") {
    const auto whole = play(reply_of(24 * reply_ms), 12, 400);
    const auto pieces = play(reply_of(24 * reply_ms), 12, 400, 100);
    CHECK(whole.digest == pieces.digest);
    CHECK(whole.samples == pieces.samples);
    CHECK(pieces.most_waiting > 0); // The rest stayed with the transport.
}

TEST_CASE("the end of a stream waits its turn behind a full pool") {
    // Packet, padded tail and media_end all arrive in one read.
    const auto smooth = play(reply_of(24 * 500 + 7), 0, 0);
    const auto late = play(reply_of(24 * 500 + 7), 3, 700);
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

TEST_CASE("a cancel by the server waits only for the packets ahead of it") {
    VirtualSim sim(reply_of(240'000));
    start(sim);
    REQUIRE(sim.until([&] { return sim.robot->link().counts().packets_down >= 12; }));
    sim.network.stalled = true;
    sim.run(400);
    sim.server.cancel_turn();
    sim.pass();
    sim.network.stalled = false;
    const auto landed = sim.clock.now().us;
    REQUIRE(sim.until([&] { return sim.robot->link().counts().peer_cancels == 1; }, 1000));
    // 20 packets were late and the empty pool took 12, so 8 of 20 ms are ahead.
    CHECK(sim.clock.now().us - landed >= 100'000);
    CHECK(sim.clock.now().us - landed <= 180'000);
    const auto rendered = sim.robot->media().played().samples();
    sim.run(50);
    CHECK(sim.robot->media().played().samples() == rendered);
    CHECK(sim.server.trace.back() == "cancelled stream=2");
    CHECK(sim.robot->link().counts().sessions == 1); // Its 100 ms began when it was read.
    CHECK(sim.robot->link().counts().aborts == 0);
}

TEST_CASE("a lost connection behind a full pool is noticed and replaced") {
    VirtualSim sim(reply_of(240'000));
    fill(sim);
    sim.network.lose();
    REQUIRE(sim.until([&] { return !sim.robot->link().online(); }, 400));
    REQUIRE(sim.online());
    CHECK(sim.robot->link().counts().sessions == 2);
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
