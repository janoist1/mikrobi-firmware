#include <doctest.h>

#include "../FW-058/fakes/audio.hpp"
#include "audio/audio.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::audio;
using test::make_request;
constexpr auto forever = UINT64_MAX;
constexpr hal::Buffer buffer(std::uint16_t slot) { return {{1, slot}, 320}; }
constexpr hal::AudioBlock block(std::uint16_t slot, unsigned first, unsigned frames = 240) {
    return {{{1, slot}, frames * 2}, {first}, {frames}, {24000}};
}

struct Device final : Output {
    Device() : Output(48000) {}
    int pending{};
    unsigned clears{}, flushes{};
    bool good = true;
    bool write(const Block &, unsigned frames) noexcept override {
        if (good) {
            pending += static_cast<int>(frames);
        }
        return good;
    }
    int queued(bool discard) noexcept override {
        const auto result = pending;
        if (discard) {
            pending = 0;
            ++clears;
        }
        return result;
    }
    bool flush() noexcept override {
        ++flushes;
        return good;
    }
};

struct Rig {
    Pool pool;
    test::SteppedClock clock;
    Device device;
    Playback speaker{pool, clock, device};
    test::Events<hal::PlayedAudio> events;
    Status submit(std::uint16_t index, std::uint64_t due = forever) {
        return speaker.play(make_request(1, index + 1U, due), block(index, index * 240U),
                            events.receiver());
    }
};

} // namespace

TEST_CASE("admission preserves ownership and rejects invalid blocks") {
    Rig r;
    auto &port = r.speaker;
    CHECK(port.state() == State::idle);
    auto bad = block(0, 0);
    bad.pcm.bytes = 479;
    const auto request = make_request(1, 1, forever);
    CHECK(port.play(request, bad, r.events.receiver()) == Status::invalid);
    bad = block(0, 0);
    bad.rate.hz = 16000;
    CHECK(port.play(request, bad, r.events.receiver()) == Status::unsupported);
    CHECK(port.play(request, block(0, 1), r.events.receiver()) == Status::invalid);
    CHECK(port.play(request, block(0, 0), {}) == Status::invalid);
    CHECK(r.submit(0, 0) == Status::timed_out);
    CHECK(r.pool.available({1, 0}));
    REQUIRE(r.submit(0) == Status::ok);
    CHECK(port.state() == State::running);
    CHECK_FALSE(r.pool.available({1, 0}));
    CHECK(port.play(make_request(1, 2, forever), block(0, 240), r.events.receiver()) ==
          Status::invalid);
    CHECK(r.submit(1) == Status::ok);
    CHECK(r.submit(2) == Status::ok);
    CHECK(r.submit(3) == Status::ok);
    CHECK(r.submit(4) == Status::busy);
    CHECK(r.pool.available({1, 4}));
    CHECK(port.counts().busy == 1);
    port.cancel({1});
    port.poll();
    CHECK(r.events.count == 4);
}

TEST_CASE("cancel purges queued sound and returns every loan once") {
    Rig r;
    auto &port = r.speaker;
    REQUIRE(r.submit(0) == Status::ok);
    REQUIRE(r.submit(1) == Status::ok);
    r.clock.set(10000);
    port.poll();
    REQUIRE(r.device.pending > 0);
    r.device.pending -= 200;
    port.cancel({1});
    port.cancel({1});
    CHECK(port.state() == State::cancelled);
    CHECK(r.device.pending == 0);
    CHECK(r.device.clears == 1);
    CHECK_FALSE(r.pool.available({1, 0}));
    CHECK(r.events.count == 0);
    port.poll();
    port.poll();
    CHECK(port.state() == State::idle);
    REQUIRE(r.events.count == 2);
    for (std::uint16_t i = 0; i < 2; ++i) {
        const auto &event = r.events.values[i];
        CHECK(event.transfer.result.status == Status::cancelled);
        CHECK(event.transfer.result.operation.sequence == i + 1U);
        CHECK(event.transfer.buffer.slot == i);
        CHECK(r.pool.available({1, i}));
        CHECK(event.rendered.value == (i == 0 ? 100U : 0U));
        CHECK(event.transfer.bytes == 2 * event.rendered.value);
    }
    CHECK(r.submit(0) == Status::stale);
    CHECK(port.play(make_request(2, 1, forever), block(0, 0), r.events.receiver()) == Status::ok);
    port.cancel({1});
    CHECK(port.state() == State::running);
    port.cancel({2});
    port.poll();
    CHECK(port.counts().returned == 3);
}

TEST_CASE("deadline equality wins and callbacks stay ordered") {
    Rig r;
    REQUIRE(r.submit(0) == Status::ok);
    REQUIRE(r.submit(1, 5000) == Status::ok);
    r.clock.set(5000);
    r.speaker.poll();
    CHECK(r.events.count == 0);
    r.speaker.cancel({1});
    r.speaker.poll();
    REQUIRE(r.events.count == 2);
    CHECK(r.events.values[0].transfer.result.status == Status::cancelled);
    CHECK(r.events.values[1].transfer.result.status == Status::timed_out);
    CHECK(r.events.values[1].transfer.bytes == 0);
}

TEST_CASE("final drain waits for stream consumption") {
    Rig r;
    auto &port = r.speaker;
    REQUIRE(port.play(make_request(1, 1, forever), block(0, 0, 120), r.events.receiver()) ==
            Status::ok);
    CHECK(port.state() == State::draining);
    port.drain();
    CHECK(port.play(make_request(1, 2, forever), block(1, 120), r.events.receiver()) ==
          Status::busy);
    r.clock.set(9999);
    port.poll();
    CHECK(r.device.pending == 0);
    r.clock.set(10000);
    port.poll();
    CHECK(r.device.pending == 240);
    CHECK(r.events.count == 0);
    CHECK(r.device.flushes == 1);
    r.device.pending = 0;
    port.poll();
    CHECK(port.state() == State::idle);
    CHECK(port.counts().drains == 1);
    REQUIRE(r.events.count == 1);
    CHECK(r.events.values[0].rendered.value == 120);
    CHECK(r.events.values[0].transfer.result.status == Status::ok);
}

TEST_CASE("silence and underrun stop at drain") {
    Rig r;
    NumericSink sink(44100);
    Playback port(r.pool, r.clock, sink);
    REQUIRE(port.play(make_request(1, 1, forever), block(0, 0), r.events.receiver()) == Status::ok);
    for (unsigned i = 1; i <= 3; ++i) {
        r.clock.set(10000 * i);
        port.poll();
    }
    port.drain();
    r.clock.set(40000);
    port.poll();
    CHECK(sink.frames_seen == 1323);
    CHECK(sink.peak == 0);
    CHECK(port.counts().underruns == 2);
    CHECK(port.counts().silence_frames == 882);
    CHECK(port.counts().core_frames == 240);
    CHECK(port.state() == State::idle);
}

TEST_CASE("device failure relinquishes output") {
    Rig r;
    REQUIRE(r.submit(0) == Status::ok);
    r.speaker.drain();
    r.device.good = false;
    r.clock.set(10000);
    r.speaker.poll();
    REQUIRE(r.events.count == 1);
    CHECK(r.events.values[0].transfer.result.status == Status::io_error);
    CHECK(r.events.values[0].rendered.value == 0);
    CHECK(r.pool.available({1, 0}));
}

namespace {
struct Mic final : Microphone {
    Mic() : Microphone(48000) {}
    using Microphone::backlog_exceeded;
    int opens{}, stops{}, bytes{};
    bool open_device() noexcept override {
        ++opens;
        return true;
    }
    bool resume() noexcept override { return opens > 0; }
    int available_bytes() noexcept override { return bytes; }
    int receive(Block &samples, int count) noexcept override {
        samples.fill(1);
        return count;
    }
    void stop() noexcept override { ++stops; }
};

} // namespace

TEST_CASE("recording needs explicit consent and cancel stops input") {
    Rig r;
    Mic mic;
    Capture in(r.pool, r.clock, mic);
    test::Events<hal::CapturedAudio> events;
    const auto request = make_request(1, 1, forever);
    CHECK(mic.open() == Status::unavailable);
    CHECK(in.capture(request, buffer(0), {16000}, events.receiver()) == Status::unavailable);
    CHECK(mic.opens == 0);
    REQUIRE(mic.open(MicToken::enable) == Status::ok);
    CHECK(mic.opens == 1);
    CHECK(in.capture(request, {{1, 0}, 319}, {16000}, events.receiver()) == Status::invalid);
    CHECK(in.capture(request, buffer(0), {24000}, events.receiver()) == Status::unsupported);
    REQUIRE(in.capture(request, buffer(0), {16000}, events.receiver()) == Status::ok);
    r.clock.set(10000);
    in.poll();
    CHECK(events.count == 0);
    in.cancel({1});
    CHECK(mic.stops == 1);
    in.poll();
    REQUIRE(events.count == 1);
    CHECK(events.values[0].transfer.result.status == Status::cancelled);
    CHECK(events.values[0].frames.value == 0);
    CHECK(r.pool.available({1, 0}));
}

TEST_CASE("lost capture advances the sample clock") {
    Rig r;
    Mic mic;
    REQUIRE(mic.open(MicToken::enable) == Status::ok);
    mic.bytes = 960;
    Capture in(r.pool, r.clock, mic);
    test::Events<hal::CapturedAudio> events;
    REQUIRE(in.capture(make_request(1, 1, forever), buffer(0), {16000}, events.receiver()) ==
            Status::ok);
    r.clock.set(10000);
    in.poll();
    r.clock.set(20000);
    in.poll();
    REQUIRE(in.capture(make_request(1, 2, forever), buffer(0), {16000}, events.receiver()) ==
            Status::ok);
    in.drain();
    r.clock.set(30000);
    in.poll();
    REQUIRE(events.count == 2);
    CHECK(events.values[1].first.value == 320);
    CHECK(in.counts().lost_frames == 160);
    CHECK(in.state() == State::idle);
}

TEST_CASE("device timeout accounts for each queued prefix") {
    Rig r;
    REQUIRE(r.submit(0) == Status::ok);
    REQUIRE(r.submit(1, 21000) == Status::ok);
    r.speaker.drain();
    r.clock.set(10000);
    r.speaker.poll();
    r.clock.set(20000);
    r.speaker.poll();
    REQUIRE(r.device.pending == 960);
    r.device.pending = 360;
    r.clock.set(21000);
    r.speaker.poll();
    REQUIRE(r.events.count == 2);
    CHECK(r.events.values[0].rendered.value == 240);
    CHECK(r.events.values[0].transfer.result.status == Status::ok);
    CHECK(r.events.values[1].transfer.result.status == Status::timed_out);
    CHECK(r.events.values[1].rendered.value == 60);
    CHECK(r.device.pending == 0);
    CHECK(r.speaker.state() == State::idle);
}

TEST_CASE("live input waits for a full block and fails closed on overrun") {
    Rig r;
    Mic mic;
    REQUIRE(mic.open(MicToken::enable) == Status::ok);
    Capture in(r.pool, r.clock, mic);
    test::Events<hal::CapturedAudio> events;
    for (std::uint16_t i = 0; i < 2; ++i) {
        REQUIRE(in.capture(make_request(1, i + 1U, forever), buffer(i), {16000},
                           events.receiver()) == Status::ok);
    }
    mic.bytes = 958;
    r.clock.set(10000);
    in.poll();
    CHECK(events.count == 0);
    mic.bytes += 2;
    in.poll();
    REQUIRE(events.count == 1);
    CHECK(events.values[0].frames.value == 160);
    CHECK_FALSE(mic.backlog_exceeded(9600));
    REQUIRE(mic.backlog_exceeded(9602));
    r.clock.set(20000);
    in.poll();
    REQUIRE(events.count == 2);
    CHECK(events.values[1].transfer.result.status == Status::io_error);
    CHECK(events.values[1].transfer.bytes == 0);
    CHECK(mic.stops == 1);
}
