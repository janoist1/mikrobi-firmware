#include "mikrobi/audio/playout.hpp"

#include "allocation.hpp"
#include "audio/audio.hpp"
#include <doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <type_traits>

namespace {
using namespace mikrobi;
using namespace mikrobi::audio;
using hal::Status;
constexpr PlaybackStream first{{1}, 2}, second{{2}, 4};
constexpr auto down = opus::Direction::down;
static_assert(!std::is_move_constructible_v<Playout>);

struct Clock final : hal::MonotonicClock, opus::Meter {
    std::uint64_t time{};
    hal::MonotonicTime now() const noexcept override { return {time}; }
    opus::Usage read() const noexcept override { return {}; }
};

struct HostPool final : PlaybackPool {
    Pool slots{5};
    NumericSink sink{24000};
    Playback port;
    explicit HostPool(const Clock &clock) : port(slots, clock, sink) {}
    Pool::Pcm &samples(hal::BufferHandle h) noexcept override { return slots.samples(h); }
    void seal() noexcept override { port.drain(); }
    bool idle() const noexcept override { return port.state() == State::idle; }
    std::uint64_t underruns() const noexcept override { return port.counts().underruns; }
    std::uint64_t consumed() const noexcept override { return port.counts().host_frames; }
};

// The device can retain all DMA buffers through cancellation. Only poll
// dispatches terminal prefixes. Replaying a returned event never frees a slot.
struct Device final : hal::AudioPlayback, PlaybackPool {
    explicit Device(const Clock &) {}
    struct Job {
        hal::Request request;
        hal::AudioBlock block;
        hal::Receiver<hal::PlayedAudio> receiver;
    };
    std::array<Pool::Pcm, 7> pcm{};
    std::array<Job, 7> jobs{};
    unsigned size{}, stops{}, seals{}, limit = 7, prefix{};
    std::uint64_t gaps{}, muted{}, now{}, retired{}, used{};
    bool release{}, fail{}, reuse{};
    Status admission = Status::ok;
    hal::Receiver<hal::PlayedAudio> last{};
    hal::PlayedAudio returned{};

    Pool::Pcm &samples(hal::BufferHandle h) noexcept override {
        for (unsigned i = 0; i < size; ++i) {
            reuse |= jobs[i].block.pcm.handle == h;
        }
        return pcm.at(h.slot - 4U);
    }
    void seal() noexcept override { ++seals; }
    bool idle() const noexcept override { return size == 0; }
    std::uint64_t underruns() const noexcept override { return gaps; }
    std::uint64_t consumed() const noexcept override { return used; }
    Status play(hal::Request r, hal::AudioBlock block,
                hal::Receiver<hal::PlayedAudio> receiver) noexcept override {
        if (size == limit) {
            return Status::busy;
        }
        if (admission != Status::ok) {
            return admission;
        }
        jobs[size++] = {r, block, receiver};
        return Status::ok;
    }
    void cancel(hal::Generation id) noexcept override {
        ++stops;
        retired = id.value;
        muted = now;
    }
    void poll() noexcept override {
        if (!release || !size) {
            return;
        }
        const auto head = jobs[0];
        std::move(jobs.begin() + 1, jobs.begin() + size, jobs.begin());
        --size;
        const auto op = head.request.operation;
        const auto result = op.generation.value <= retired ? Status::cancelled
                                                           : (fail ? Status::io_error : Status::ok);
        const auto count = result == Status::ok ? head.block.pcm.bytes / 2 : prefix;
        prefix = 0;
        used += count;
        returned = {{{op, result}, head.block.pcm.handle, count * 2}, {count}};
        last = head.receiver;
        last.notify(last.context, returned);
    }
};

template <typename Output> struct Rig {
    Clock clock;
    opus::Storage storage;
    const unsigned frame;
    opus::Codec codec;
    Output output;
    Playout player;
    opus::Packet packet;
    PlaybackStream stream = first;
    unsigned accepted{};

    explicit Rig(unsigned ms = 20)
        : frame(ms * 24), codec(storage, clock, clock, {ms, ms}), output(clock),
          player(codec, ms, clock, port(), output, {5, 4}) {
        opus::Capture signal{};
        for (unsigned i = 0; i < signal.size(); ++i) {
            signal[i] = static_cast<std::int16_t>((static_cast<int>(i % 71) - 35) * 400);
        }
        REQUIRE(codec.open(opus::Direction::up, {1}) == Status::ok);
        REQUIRE(codec.upload({1}, {{{}, ms * 32}, {}, {ms * 16}, {16000}}, signal) == Status::ok);
        opus::Output encoded;
        REQUIRE(codec.step({}, encoded) == Status::ok);
        packet = encoded.packet;
        open(first);
    }
    hal::AudioPlayback &port() {
        if constexpr (std::is_same_v<Output, HostPool>) {
            return output.port;
        } else {
            return output;
        }
    }
    void open(PlaybackStream next) {
        REQUIRE(player.begin(next) == Status::ok);
        stream = next;
        accepted = 0;
    }
    Status send(bool padded = false) {
        const auto status = player.packet(stream.generation,
                                          {stream.id, accepted, accepted * frame, padded}, packet);
        if (status == Status::ok) {
            ++accepted;
        }
        return status;
    }
    void push(unsigned n) {
        for (unsigned i = 0; i < n; ++i) {
            REQUIRE(send() == Status::ok);
        }
    }
    void tick(unsigned us = 10000) {
        clock.time += us;
        REQUIRE(player.poll() == Status::ok);
    }
    void end(unsigned trim = 0) {
        REQUIRE(player.end(stream, {accepted, accepted * frame - trim}) == Status::ok);
    }
    wire::Playout take(bool drained) {
        const auto report = player.report();
        REQUIRE(report.has_value());
        CHECK(report->stream.generation.value == stream.generation.value);
        CHECK(report->stream.id == stream.id);
        CHECK(report->counts.drained == drained);
        CHECK_FALSE(player.report());
        return report->counts;
    }
    void stop() { REQUIRE(player.cancel(stream, clock.now()) == Status::ok); }
    void reclaim() {
        while (output.size) {
            tick(1000);
        }
    }
};
using Host = Rig<HostPool>;
using Fake = Rig<Device>;
} // namespace

TEST_CASE("two packets prime independently of TX capacity") {
    Host r;
    r.push(1);
    r.tick(0);
    CHECK(r.output.port.counts().accepted == 0);
    r.push(1);
    r.tick(0);
    CHECK(r.output.port.counts().accepted == 4);
    CHECK(r.output.sink.frames_seen == 0);
    CHECK(r.player.begin(second) == Status::busy);
    for (unsigned i = 1; i <= 4; ++i) {
        r.tick();
        CHECK(r.output.sink.frames_seen == 240 * i);
        CHECK_FALSE(r.player.report());
    }
    CHECK(r.output.sink.peak > 0);
    r.end();
    CHECK(r.take(true).played == 960);
    CHECK(r.output.port.state() == State::idle);
}

TEST_CASE("steady arrivals lower the next start to one packet") {
    Host r;
    for (unsigned i = 0; i < 9; ++i) {
        r.push(1);
        r.tick(0);
        r.tick();
        r.tick();
    }
    r.end();
    r.tick();
    r.tick();
    CHECK(r.take(true).underruns == 0);
    r.open(second);
    r.push(1);
    r.tick(0);
    CHECK(r.output.port.state() == State::running);
    r.stop();
    r.open({{3}, 2});
    CHECK(r.player.prime_packets() == 2);
    r.stop();
}

TEST_CASE("jitter raises rebuffer to at most one hundred milliseconds") {
    Host r;
    for (unsigned i = 0; i < 6; ++i) {
        r.push(1);
        r.tick(50000);
        for (unsigned j = 0; j < 4; ++j) {
            r.tick(0);
        }
    }
    CHECK(r.player.prime_packets() == 5);
    r.stop();
    r.open(second);
    r.push(4);
    r.tick(0);
    CHECK(r.output.port.state() == State::idle);
    r.push(1);
    r.tick(0);
    CHECK(r.output.port.state() == State::running);
    r.stop();
}

TEST_CASE("real underruns require a fresh prime without losing speech") {
    Host r;
    r.push(2);
    r.tick(0);
    for (unsigned i = 0; i < 6; ++i) {
        r.tick();
    }
    REQUIRE(r.output.underruns() == 2);
    r.push(1);
    r.tick(0);
    CHECK(r.output.port.counts().accepted == 4);
    r.end();
    r.tick(0);
    r.tick();
    r.tick();
    const auto drain = r.take(true);
    CHECK(drain.underruns == 2);
    CHECK(drain.played == 1440);
}

TEST_CASE("empty and single packet replies drain only after end") {
    Host r;
    r.end();
    CHECK(r.take(true).played == 0);
    r.open(second);
    r.push(1);
    r.end();
    r.tick(0);
    r.tick();
    CHECK_FALSE(r.player.report());
    r.tick();
    const auto drain = r.take(true);
    CHECK(drain.accepted == 1);
    CHECK(drain.played == 480);
    CHECK(drain.queued_ms == 0);
    CHECK(r.output.port.counts().drains == 1);
}

TEST_CASE("padded tails hold until end and never reach the sink") {
    for (unsigned ms : {20U, 40U, 60U}) {
        for (unsigned valid : {1U, 239U, 240U, 241U, ms * 24 - 1}) {
            Host r(ms);
            r.push(1);
            REQUIRE(r.send(true) == Status::ok);
            r.tick(0);
            for (unsigned i = 0; i < ms / 10; ++i) {
                r.tick();
            }
            CHECK(r.output.sink.frames_seen <= r.frame);
            CHECK_FALSE(r.player.report());
            r.end(r.frame - valid);
            r.tick(0);
            const unsigned total = r.frame + valid;
            for (unsigned i = 0; i < (total + 239) / 240; ++i) {
                if (r.output.sink.frames_seen == total) {
                    break;
                }
                r.tick();
            }
            CHECK(r.output.sink.frames_seen == total);
            CHECK(r.take(true).played == total);
        }
    }
}

TEST_CASE("one held packet reports no playable time before end") {
    Host r;
    REQUIRE(r.send(true) == Status::ok);
    r.tick(200000);
    const auto held = r.take(false);
    CHECK(held.accepted == 1);
    CHECK(held.queued_ms == 0);
    CHECK(held.played == 0);
    CHECK(r.output.port.counts().accepted == 0);
    r.end(479);
    r.tick(0);
    r.tick();
    CHECK(r.take(true).played == 1);
    CHECK(r.output.sink.frames_seen == 1);
}

TEST_CASE("packet and duration caps include every TX loan and held suffix") {
    for (unsigned ms : {20U, 40U, 60U}) {
        Host r(ms);
        const unsigned cap = 240 / ms;
        r.push(cap);
        r.tick(0);
        CHECK(r.send() == Status::busy);
        for (unsigned i = 1; i < ms / 10; ++i) {
            r.tick();
            CHECK(r.send() == Status::busy);
        }
        CHECK(r.player.overflows() == ms / 10);
        r.tick();
        REQUIRE(r.send(true) == Status::ok);
        r.end(1);
        for (unsigned i = 0; i < 24; ++i) {
            r.tick();
        }
        CHECK(r.output.sink.frames_seen == (cap + 1) * r.frame - 1);
        CHECK(r.take(true).accepted == cap + 1);
    }
}

TEST_CASE("story reports track completed samples on a fixed cadence") {
    Host r;
    r.push(2);
    r.tick(0);
    for (unsigned i = 1; i <= 200; ++i) {
        if (i % 2 == 0 && i < 198) {
            r.push(1);
        }
        if (i == 198) {
            r.end();
        }
        r.tick();
        if (i % 20) {
            CHECK_FALSE(r.player.report());
        } else {
            const auto report = r.take(i == 200);
            CHECK(report.accepted == r.accepted);
            CHECK(report.played == i * 240);
            CHECK(report.queued_ms == (i == 200 ? 0 : 40));
            CHECK(report.underruns == 0);
        }
    }
    CHECK(r.output.sink.frames_seen == 48000);
}

TEST_CASE("late TX and busy preserve order and floor queued time") {
    Fake r;
    opus::Storage storage;
    opus::Codec reference(storage, r.clock, r.clock);
    opus::Output decoded;
    REQUIRE(reference.open(down, {1}) == Status::ok);
    REQUIRE(reference.download({1}, r.packet, false) == Status::ok);
    REQUIRE(reference.download({1}, r.packet, true) == Status::ok);
    REQUIRE(reference.finish({1}, {721}) == Status::ok);
    REQUIRE(reference.step({}, decoded) == Status::ok);
    r.output.limit = 1;
    r.push(1);
    REQUIRE(r.send(true) == Status::ok);
    r.end(239);
    r.tick(0);
    REQUIRE(r.output.size == 1);
    CHECK(std::equal(r.output.pcm[0].begin(), r.output.pcm[0].end(), decoded.pcm.begin()));
    r.tick(199999);
    CHECK_FALSE(r.player.report());
    r.tick(1);
    auto report = r.take(false);
    CHECK(report.accepted == 2);
    CHECK(report.played == 0);
    CHECK(report.queued_ms == 30);
    r.output.release = true;
    for (unsigned i = 1; i < 4; ++i) {
        r.tick(200000);
        report = r.take(false);
        CHECK(report.played == i * 240);
        CHECK(report.queued_ms == (721 - i * 240) / 24);
        REQUIRE(r.output.size == 1);
        if (i == 2) {
            REQUIRE(reference.step({}, decoded) == Status::ok);
        }
        const auto start = decoded.pcm.begin() + (i % 2) * 240;
        const auto count = i == 3 ? 1 : 240;
        CHECK(std::equal(start, start + count, r.output.pcm[i].begin()));
        CHECK(r.output.jobs[0].block.first.value == i * 240);
        CHECK(r.output.jobs[0].request.operation.sequence == i + 1);
    }
    CHECK_FALSE(r.output.reuse);
    CHECK(r.output.seals == 1);
    r.tick();
    CHECK(r.take(true).played == 721);
}

TEST_CASE("blocked writer cannot delay mute purge or decoder reset") {
    Fake r;
    r.push(12);
    r.tick(0);
    REQUIRE(r.output.size > 0);
    const auto fresh = r.output.pcm[0];
    REQUIRE(r.codec.depth(down) > 0);
    r.output.now = r.clock.time = 420000;
    r.stop();
    CHECK(r.output.muted == 420000);
    CHECK(r.output.retired == 1);
    CHECK(r.codec.depth(down) == 0);
    CHECK(r.codec.download({1}, r.packet, false) == Status::stale);
    CHECK_FALSE(r.player.report());
    CHECK_FALSE(r.player.cancelled(first));
    CHECK(r.player.begin(second) == Status::busy);
    r.output.release = true;
    r.output.prefix = 91;
    r.tick(0);
    const auto retired = r.output.returned;
    r.stop();
    CHECK(r.output.stops == 1);
    r.reclaim();
    const auto ack = r.player.cancelled(first);
    REQUIRE(ack.has_value());
    CHECK(ack->playback_stream == 2);
    CHECK(ack->played == 91);
    r.open(second);
    r.output.release = false;
    r.push(2);
    r.tick(0);
    REQUIRE(r.output.size == 4);
    CHECK(r.output.pcm[0] == fresh);
    r.output.release = true;
    r.output.last.notify(r.output.last.context, retired);
    r.end();
    for (unsigned i = 0; i < 4; ++i) {
        r.tick();
    }
    CHECK(r.take(true).played == 960);
    REQUIRE(r.player.cancelled(second));
    CHECK(r.player.cancelled(second)->played == 960);
}

TEST_CASE("stream fences reject crossed cancels and stale media on ID reuse") {
    Host r;
    r.push(1);
    r.stop();
    REQUIRE(r.player.cancelled(first));
    CHECK(r.player.cancelled(first)->played == 0);
    CHECK(r.player.begin(first) == Status::stale);
    CHECK(r.player.begin({{2}, 3}) == Status::invalid);
    r.open({{2}, 2});
    const PlaybackStream wrong{{2}, 4};
    for (const auto other : {first, wrong}) {
        CHECK(r.player.packet(other.generation, {other.id, 0, 0, false}, r.packet) ==
              Status::stale);
        CHECK(r.player.end(other, {0, 0}) == Status::stale);
        CHECK(r.player.cancel(other, r.clock.now()) == Status::stale);
        CHECK_FALSE(r.player.cancelled(other));
    }
    r.push(2);
    r.end();
    r.tick(0);
    r.tick();
    r.stop();
    r.stop();
    CHECK(r.output.sink.frames_seen == 240);
    CHECK(r.output.port.counts().returned == 4);
    REQUIRE(r.player.cancelled(r.stream));
    CHECK(r.player.cancelled(r.stream)->played == 240);
    CHECK_FALSE(r.player.report());
}

TEST_CASE("fence watchdog preserves margin and never recycles outstanding loans") {
    constexpr auto trigger = Playout::abort_trigger_us;
    for (const unsigned wake : {trigger, trigger + Playout::wake_lag_us, 100000U}) {
        Fake r;
        r.output.limit = 1;
        r.push(2);
        r.tick(0);
        r.clock.time = trigger - 10000;
        REQUIRE(r.player.cancel(first, {0}) == Status::ok);
        r.tick(9999);
        r.stop();
        r.output.release = wake != trigger;
        r.clock.time = wake;
        CHECK(r.player.poll() == Status::timed_out);
        if (!r.output.release) {
            CHECK(r.player.begin(second) == Status::busy);
            r.output.release = true;
        }
        CHECK(r.player.poll() == Status::timed_out);
        REQUIRE(r.player.cancelled(first));
        r.open(second);
        r.stop();
    }
}

TEST_CASE("a stalled TX gets the full progress window") {
    Fake r;
    r.push(2);
    r.tick(0);
    r.output.release = true;
    r.tick(999999);
    r.output.release = false;
    r.tick(999999);
    ++r.clock.time;
    CHECK(r.player.poll() == Status::timed_out);
    CHECK(r.output.stops == 1);
    r.output.release = true;
    r.reclaim();
    REQUIRE(r.player.cancelled(first));
    CHECK(r.player.cancelled(first)->played == 240);
    CHECK_FALSE(r.player.report());
}

TEST_CASE("invalid ends and corrupt packets purge before reuse") {
    Host r;
    r.push(2);
    r.tick(0);
    CHECK(r.player.end(first, {1, 960}) == Status::invalid);
    CHECK(r.output.port.state() == State::idle);
    r.open(second);
    REQUIRE(r.send(true) == Status::ok);
    CHECK(r.player.end(second, {1, 480}) == Status::corrupt);
    r.open({{3}, 6});
    CHECK(r.player.packet({3}, {6, 0, 0, false}, {}) == Status::corrupt);
    CHECK(r.send() == Status::stale);
    r.open({{4}, 8});
    CHECK(r.player.packet({4}, {8, 1, 0, false}, r.packet) == Status::invalid);
    r.open({{5}, 10});
    CHECK(r.player.packet({5}, {10, 0, 1, false}, r.packet) == Status::invalid);
    r.open({{6}, 12});
    r.push(1);
    r.end();
    CHECK(r.send() == Status::invalid);
    CHECK(r.output.sink.frames_seen == 0);
}

TEST_CASE("TX failure counts only the rendered prefix and cannot drain") {
    Fake r;
    r.output.admission = Status::unavailable;
    r.push(2);
    CHECK(r.player.poll() == Status::unavailable);
    r.open(second);
    r.output.admission = Status::ok;
    r.push(2);
    r.end();
    r.tick(0);
    r.output.prefix = 79;
    r.output.release = r.output.fail = true;
    CHECK(r.player.poll() == Status::io_error);
    CHECK_FALSE(r.player.report());
    r.reclaim();
    REQUIRE(r.player.cancelled(second));
    CHECK(r.player.cancelled(second)->played == 79);
}

TEST_CASE("independent pumps allocate nothing and isolate underruns") {
    Fake a, b;
    a.push(2);
    b.push(2);
    const auto before = test::allocation_count();
    const auto one = a.player.poll();
    const auto two = b.player.poll();
    const auto after = test::allocation_count();
    CHECK(after == before);
    CHECK(one == Status::ok);
    CHECK(two == Status::ok);
    a.output.gaps = 3;
    a.tick(245000);
    CHECK(a.take(false).underruns == 3);
    CHECK_FALSE(b.player.report());
    a.tick(155000);
    CHECK(a.take(false).underruns == 3);
    b.tick(200000);
    CHECK(b.take(false).underruns == 0);
    a.output.release = b.output.release = true;
    a.stop();
    b.stop();
    a.reclaim();
    b.reclaim();
}
