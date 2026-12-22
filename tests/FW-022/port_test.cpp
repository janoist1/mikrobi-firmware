#include "mikrobi/audio/playout.hpp"

#include "audio/audio.hpp"
#include <doctest.h>

namespace {
using namespace mikrobi;
using namespace mikrobi::audio;
using hal::Status;
constexpr PlaybackStream stream{{1}, 2}, next{{2}, 4};

// Device consumption is independent of poll. Each pull removes the queued prefix.
struct Speaker final : Output {
    int pending{};
    Speaker() : Output(24000, Pacing::device) { REQUIRE(set_device_period(720, 24000)); }
    bool write(const Block &, unsigned frames) noexcept override {
        pending += static_cast<int>(frames);
        return true;
    }
    int queued(bool discard) noexcept override {
        const auto count = pending;
        if (discard) {
            pending = 0;
        }
        return count;
    }
    bool flush() noexcept override { return true; }
};

struct Pump final : PlaybackPool, hal::MonotonicClock, opus::Meter {
    std::uint64_t time{};
    Pool slots;
    Speaker speaker;
    Playback port{slots, *this, speaker};
    opus::Storage storage;
    opus::Codec codec{storage, *this, *this};
    Playout player{codec, 20, *this, port, *this, {1, 4}};

    void advance_to(std::uint64_t us) {
        REQUIRE(us >= time);
        time = us;
    }
    hal::MonotonicTime now() const noexcept override { return {time}; }
    opus::Usage read() const noexcept override { return {}; }
    Pool::Pcm &samples(hal::BufferHandle h) noexcept override { return slots.samples(h); }
    void seal() noexcept override { port.drain(); }
    bool idle() const noexcept override { return port.state() == State::idle; }
    std::uint64_t underruns() const noexcept override { return port.counts().underruns; }

    void start() {
        REQUIRE(player.begin(stream) == Status::ok);
        for (unsigned i = 0; i < 2; ++i) {
            REQUIRE(player.packet({1}, {2, i, 480 * i, false}, {{0x08}, 1}) == Status::ok);
        }
        REQUIRE(player.poll() == Status::ok);
        REQUIRE(player.poll() == Status::ok);
        REQUIRE(speaker.pending == 960);
    }
};

struct Writer {
    std::uint64_t available_us{};
    std::uint64_t written{}, aborted{};
    unsigned attempts{};

    void pass(Pump &pump, hal::MonotonicTime detected) {
        if (written || aborted) {
            return;
        }
        // Model a separate transport pass 10 ms after the watchdog wakes.
        const auto decision = pump.player.cancel(stream, detected);
        pump.advance_to(pump.time + 10000);
        if (decision == Status::timed_out) {
            aborted = pump.time;
            return;
        }
        REQUIRE(decision == Status::ok);
        if (pump.player.cancelled(stream)) {
            ++attempts;
            if (pump.time >= available_us) {
                written = pump.time;
            }
        }
    }
};
} // namespace

TEST_CASE("device drain waits for underrun silence after the last loan") {
    Pump p;
    p.start();
    p.advance_to(40000);
    p.speaker.pending = 0;
    REQUIRE(p.player.poll() == Status::ok);
    REQUIRE(p.port.counts().returned == 4);
    REQUIRE(p.speaker.pending == 240);
    REQUIRE(p.player.end(stream, {2, 960}) == Status::ok);
    REQUIRE(p.port.state() == State::draining);
    CHECK_FALSE(p.player.report());
    CHECK(p.player.begin(next) == Status::busy);
    p.speaker.pending = 0;
    REQUIRE(p.player.poll() == Status::ok);
    REQUIRE(p.idle());
    const auto report = p.player.report();
    REQUIRE(report);
    CHECK(report->counts.drained);
    CHECK(report->counts.played == 960);
    CHECK(report->counts.underruns == 1);
    REQUIRE(p.player.begin(next) == Status::ok);
    CHECK(p.player.cancel(next, p.now()) == Status::ok);
}

TEST_CASE("TX progress committed before the stall deadline survives a late poll") {
    Pump p;
    p.start();
    REQUIRE(p.player.end(stream, {2, 960}) == Status::ok);
    p.advance_to(995000);
    p.speaker.pending -= 240;
    p.advance_to(1000000);
    REQUIRE(p.player.poll() == Status::ok);
    const auto progress = p.player.report();
    REQUIRE(progress);
    CHECK(progress->counts.played == 240);
    CHECK_FALSE(progress->counts.drained);
    p.advance_to(1010000);
    p.speaker.pending = 0;
    REQUIRE(p.player.poll() == Status::ok);
    const auto drain = p.player.report();
    REQUIRE(drain);
    CHECK(drain->counts.drained);
    CHECK(drain->counts.played == 960);
}

TEST_CASE("blocked cancellation writer aborts transport within the original budget") {
    for (const auto writable : {30000U, 110000U}) {
        Pump p;
        p.start();
        const auto received = p.now();
        Writer writer{writable};
        for (const auto wake : {0U, 20000U, 60000U, 90000U, 100000U}) {
            p.advance_to(wake);
            writer.pass(p, received);
        }
        CHECK(p.idle());
        CHECK(p.speaker.pending == 0);
        CHECK(writer.attempts >= 2);
        if (writable == 30000) {
            CHECK(writer.written == 30000);
            CHECK(writer.aborted == 0);
        } else {
            CHECK(writer.written == 0);
            CHECK(writer.aborted == 100000);
        }
    }
}
