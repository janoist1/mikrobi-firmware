#include "mikrobi/audio/playout.hpp"

#include "audio/audio.hpp"
#include <doctest.h>

#include <algorithm>

namespace {
using namespace mikrobi;
using namespace mikrobi::audio;
using hal::Status;
constexpr PlaybackStream stream{{1}, 2}, next{{2}, 4};

// Device consumption is independent of poll. Each pull removes the queued prefix.
struct Speaker final : Output {
    int pending{};
    explicit Speaker(unsigned period) : Output(24000, Pacing::device) {
        REQUIRE(set_device_period(static_cast<int>(period), 24000));
    }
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
    // A pull beyond the queue reports the missing bytes, as SDL does.
    void pull(unsigned frames) noexcept {
        const auto missing = static_cast<int>(frames) - pending;
        on_pull(missing > 0 ? missing * 2 : 0);
        pending = std::max(0, -missing);
    }
};

struct Pump final : PlaybackPool, hal::MonotonicClock, opus::Meter {
    std::uint64_t time{};
    Pool slots;
    Speaker speaker;
    Playback port{slots, *this, speaker};
    opus::Storage storage;
    const unsigned ms;
    opus::Codec codec;
    Playout player;
    unsigned accepted{};

    explicit Pump(unsigned duration = 20, unsigned period = 720)
        : speaker(period), ms(duration), codec(storage, *this, *this, {20, ms}),
          player(codec, ms, *this, port, *this, {1, 4}) {}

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
    std::uint64_t consumed() const noexcept override {
        return port.counts().host_frames - static_cast<unsigned>(speaker.pending);
    }

    Status send(bool padded = false) {
        const auto toc = static_cast<std::uint8_t>(ms == 60 ? 0x18 : (ms == 40 ? 0x10 : 0x08));
        const wire::Header header{stream.id, accepted, 24 * ms * accepted, padded};
        ++accepted;
        return player.packet(stream.generation, header, {{toc}, 1});
    }
    void push(unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            REQUIRE(send() == Status::ok);
        }
    }

    void start() {
        REQUIRE(player.begin(stream) == Status::ok);
        push(2);
        REQUIRE(player.poll() == Status::ok);
        REQUIRE(player.poll() == Status::ok);
        REQUIRE(speaker.pending == 960);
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
    p.speaker.pull(240);
    p.advance_to(1000000);
    REQUIRE(p.player.poll() == Status::ok);
    const auto progress = p.player.report();
    REQUIRE(progress);
    CHECK(progress->counts.played == 240);
    CHECK_FALSE(progress->counts.drained);
    p.advance_to(1010000);
    p.speaker.pull(720);
    REQUIRE(p.player.poll() == Status::ok);
    const auto drain = p.player.report();
    REQUIRE(drain);
    CHECK(drain->counts.drained);
    CHECK(drain->counts.played == 960);
}

TEST_CASE("a partial device pull restarts the stall window without a completion") {
    Pump p;
    p.start();
    p.advance_to(500000);
    p.speaker.pull(120);
    REQUIRE(p.player.poll() == Status::ok);
    CHECK(p.port.counts().returned == 0);
    p.advance_to(1499999);
    REQUIRE(p.player.poll() == Status::ok);
    p.advance_to(1500000);
    CHECK(p.player.poll() == Status::timed_out);
    REQUIRE(p.player.cancelled(stream));
    CHECK(p.player.cancelled(stream)->played == 120);
}

TEST_CASE("media held for its prime still gives the device its full window") {
    enum class Answer { end, padded_end, packet };
    for (const auto answer : {Answer::end, Answer::padded_end, Answer::packet}) {
        for (const unsigned at : {185000U, 195000U, 199999U}) {
            Pump p;
            REQUIRE(p.player.begin(stream) == Status::ok);
            REQUIRE(p.send(answer == Answer::padded_end) == Status::ok);
            p.advance_to(at);
            REQUIRE(p.player.poll() == Status::ok);
            REQUIRE(p.port.state() == State::idle);
            if (answer == Answer::packet) {
                p.push(1);
            } else {
                const auto samples = answer == Answer::end ? 480U : 479U;
                REQUIRE(p.player.end(stream, {1, samples}) == Status::ok);
            }
            // The first pump hands over a full second for the first render.
            p.advance_to(205000);
            REQUIRE(p.player.poll() == Status::ok);
            p.advance_to(1204999);
            REQUIRE(p.player.poll() == Status::ok);
            p.advance_to(1205000);
            CHECK(p.player.poll() == Status::timed_out);
        }
    }
}

TEST_CASE("a late media end drains silence queued past the stall window") {
    Pump p;
    p.start();
    for (unsigned at = 10; at <= 1500; at += 10) {
        p.advance_to(at * 1000);
        p.speaker.pull(240);
        REQUIRE(p.player.poll() == Status::ok);
    }
    REQUIRE(p.speaker.pending == 240);
    REQUIRE(p.player.end(stream, {2, 960}) == Status::ok);
    REQUIRE(p.player.poll() == Status::ok);
    CHECK_FALSE(p.player.report()->counts.drained);
    p.advance_to(1510000);
    p.speaker.pull(240);
    REQUIRE(p.player.poll() == Status::ok);
    const auto drain = p.player.report();
    REQUIRE(drain);
    CHECK(drain->counts.drained);
    CHECK(drain->counts.played == 960);
}

TEST_CASE("underrun silence cannot hide a missing media end") {
    Pump p;
    p.start();
    REQUIRE(p.send(true) == Status::ok);
    // Speech ends at 40 ms, then the device plays only silence.
    for (unsigned at = 10; at < Playout::network_limit_us / 1000; at += 10) {
        p.advance_to(at * 1000);
        p.speaker.pull(240);
        REQUIRE(p.player.poll() == Status::ok);
    }
    REQUIRE(p.underruns() > 900);
    p.advance_to(Playout::network_limit_us);
    p.speaker.pull(240);
    CHECK(p.player.poll() == Status::timed_out);
    REQUIRE(p.player.cancelled(stream));
    CHECK(p.player.cancelled(stream)->played == 960);
}

// Pump every 10 ms from any phase. The poll that sees the trigger is also late,
// the transport acts one ready-queue pass later and then tears down.
TEST_CASE("blocked cancellation writer aborts transport within the original budget") {
    for (unsigned phase = 0; phase <= Playout::pump_us; phase += 1111) {
        for (const bool blocked : {false, true}) {
            Pump p;
            p.start();
            const auto received = p.now();
            auto wake = std::min(phase, Playout::pump_us - 1);
            std::uint64_t ended = 0;
            while (!ended) {
                p.advance_to(wake >= Playout::abort_trigger_us ? wake + Playout::wake_lag_us
                                                               : wake);
                const auto decision = p.player.cancel(stream, received);
                if (decision == Status::timed_out) {
                    ended = p.time + Playout::ready_pass_us + Playout::teardown_us;
                } else if (!blocked && p.player.cancelled(stream)) {
                    ended = p.time + Playout::ready_pass_us;
                }
                wake += Playout::pump_us;
            }
            CHECK(ended <= 100000);
            CHECK((p.player.poll() == Status::timed_out) == blocked);
            CHECK(p.idle());
            CHECK(p.speaker.pending == 0);
        }
    }
}

TEST_CASE("buffered media reaches every device period without silence") {
    for (const unsigned ms : {20U, 40U, 60U}) {
        for (const unsigned period_ms : {5U, 10U, 20U, 30U, 40U, 50U}) {
            CAPTURE(ms);
            CAPTURE(period_ms);
            Pump p(ms, period_ms * 24);
            REQUIRE(p.player.begin(stream) == Status::ok);
            p.push(240 / ms);
            REQUIRE(p.player.end(stream, {p.accepted, 5760}) == Status::ok);
            REQUIRE(p.player.poll() == Status::ok);
            REQUIRE(p.player.poll() == Status::ok);
            for (unsigned at = 5; at <= 240; at += 5) {
                p.advance_to(at * 1000);
                if (at % period_ms == 0) {
                    p.speaker.pull(period_ms * 24);
                }
                if (at % 10 == 0) {
                    REQUIRE(p.player.poll() == Status::ok);
                }
            }
            if (!p.idle()) {
                p.speaker.pull(period_ms * 24);
                REQUIRE(p.player.poll() == Status::ok);
            }
            CHECK(p.port.counts().silence_frames == 0);
            const auto drain = p.player.report();
            REQUIRE(drain);
            CHECK(drain->counts.drained);
            CHECK(drain->counts.played == 5760);
            CHECK(drain->counts.underruns == 0);
        }
    }
}

TEST_CASE("a packet that beats the pump to a dry device needs no silence") {
    Pump p;
    p.start();
    p.advance_to(40000);
    p.speaker.pull(960);
    p.push(1);
    REQUIRE(p.player.poll() == Status::ok);
    CHECK(p.port.counts().silence_frames == 0);
    CHECK(p.speaker.pending == 480);
    CHECK(p.player.cancel(stream, p.now()) == Status::ok);
}

TEST_CASE("a completed prime resumes before more silence and keeps the target") {
    Pump p;
    p.start();
    p.advance_to(40000);
    p.speaker.pull(1200);
    REQUIRE(p.player.poll() == Status::ok);
    REQUIRE(p.port.counts().silence_frames == 240);
    REQUIRE(p.player.prime_packets() == 3);
    p.advance_to(60000);
    p.speaker.pull(480);
    p.push(3);
    // The late arrival raised the next target. The rebuffer gap itself must not.
    REQUIRE(p.player.prime_packets() == 4);
    REQUIRE(p.player.poll() == Status::ok);
    CHECK(p.underruns() == 3);
    CHECK(p.port.counts().silence_frames == 240);
    CHECK(p.speaker.pending == 960);
    CHECK(p.player.prime_packets() == 4);
    CHECK(p.player.cancel(stream, p.now()) == Status::ok);
}

TEST_CASE("late media end includes short pulls observed during seal") {
    Pump p;
    p.start();
    p.advance_to(40000);
    p.speaker.pull(1200);
    REQUIRE(p.player.poll() == Status::ok);
    REQUIRE(p.underruns() == 2);
    REQUIRE(p.speaker.pending == 240);
    p.speaker.pull(480);
    REQUIRE(p.player.end(stream, {2, 960}) == Status::ok);
    REQUIRE(p.underruns() == 3);
    const auto report = p.player.report();
    REQUIRE(report);
    CHECK(report->counts.drained);
    CHECK(report->counts.underruns == 3);
    CHECK(report->counts.played == 960);
}
