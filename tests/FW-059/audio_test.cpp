#include <doctest.h>

#include <algorithm>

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
    using Output::set_device_period;
    explicit Device(unsigned rate = 48000, Pacing mode = Pacing::stepped) : Output(rate, mode) {}
    int pull(int frames) noexcept {
        const auto missing = std::max(0, frames - pending);
        on_pull(missing * 2);
        pending = std::max(0, pending - frames);
        return missing;
    }
    int pending{};
    unsigned clears{}, flushes{};
    bool good = true;
    bool retain_tail = false;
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
        if (retain_tail) {
            pending = 0;
        }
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
    void put(int amount) noexcept {
        bytes += amount;
        if (on_put(amount, amount)) {
            bytes = 0;
        }
    }
    int opens{}, stops{}, bytes{};
    bool open_device() noexcept override {
        ++opens;
        return true;
    }
    bool resume() noexcept override { return opens > 0; }
    int available_bytes() noexcept override { return bytes; }
    int receive(Block &samples, int count) noexcept override {
        bytes -= count;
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
    mic.bytes = 3 * 960;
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
    for (int i = 0; i < 10; ++i) {
        mic.put(960);
    }
    CHECK(mic.bytes == 9600);
    mic.put(2);
    CHECK(mic.bytes == 0);
    for (int i = 0; i < 990; ++i) {
        mic.put(960);
    }
    CHECK(mic.bytes == 0);
    r.clock.set(20000);
    in.poll();
    REQUIRE(events.count == 2);
    CHECK(events.values[1].transfer.result.status == Status::io_error);
    CHECK(events.values[1].transfer.bytes == 0);
    CHECK(mic.stops == 1);
    REQUIRE(in.capture(make_request(2, 1, forever), buffer(0), {16000}, events.receiver()) ==
            Status::ok);
    mic.put(960);
    in.drain();
    r.clock.set(30000);
    in.poll();
    REQUIRE(events.count == 3);
    CHECK(events.values[2].transfer.result.status == Status::ok);
    CHECK(events.values[2].frames.value == 160);
}

TEST_CASE("capture rejects excess backlog even before notification") {
    Rig r;
    Mic mic;
    REQUIRE(mic.open(MicToken::enable) == Status::ok);
    Capture in(r.pool, r.clock, mic);
    test::Events<hal::CapturedAudio> events;
    REQUIRE(in.capture(make_request(1, 1, forever), buffer(0), {16000}, events.receiver()) ==
            Status::ok);
    mic.bytes = 9602;
    in.drain();
    r.clock.set(10000);
    in.poll();
    REQUIRE(events.count == 1);
    CHECK(events.values[0].transfer.result.status == Status::io_error);
    CHECK(events.values[0].transfer.bytes == 0);
}

TEST_CASE("every generation flushes once and pending sound suppresses silence") {
    Rig r;
    for (unsigned gen = 1; gen <= 2; ++gen) {
        REQUIRE(r.speaker.play(make_request(gen, 1, forever), block(0, 0), r.events.receiver()) ==
                Status::ok);
        r.clock.set((gen * 2 - 1) * 10000);
        r.speaker.poll();
        r.clock.set(gen * 20000);
        r.speaker.poll();
        CHECK(r.device.pending == 480);
        CHECK(r.speaker.counts().silence_frames == 0);
        r.speaker.drain();
        r.speaker.poll();
        r.speaker.poll();
        CHECK(r.device.flushes == gen);
        r.device.pending = 0;
        r.speaker.poll();
        CHECK(r.speaker.state() == State::idle);
    }
}

TEST_CASE("retained resampler tail completes with or without a deadline") {
    for (auto due : {std::uint64_t{50000}, forever}) {
        Rig r;
        Device sink(44100, Pacing::device);
        REQUIRE(sink.set_device_period(512, 48000));
        sink.retain_tail = true;
        Playback out(r.pool, r.clock, sink);
        REQUIRE(out.play(make_request(1, 1, due), block(0, 0), r.events.receiver()) == Status::ok);
        r.clock.set(10000);
        out.poll();
        CHECK(sink.pending == 441);
        // A 48 kHz device pulls all but the filter history of this 44.1 kHz stream.
        sink.pending = 7;
        r.clock.set(20000);
        out.poll();
        CHECK(r.events.count == 1);
        CHECK(sink.flushes == 1);
        r.clock.set(50000);
        out.poll();
        out.cancel({1});
        out.poll();
        REQUIRE(r.events.count == 1);
        CHECK(r.events.values[0].transfer.result.status == Status::ok);
        CHECK(r.events.values[0].rendered.value == 240);
    }
}

TEST_CASE("expired consumed head preserves queued and unsent neighbours") {
    Rig r;
    REQUIRE(r.submit(0, 25000) == Status::ok);
    REQUIRE(r.submit(1) == Status::ok);
    REQUIRE(r.submit(2) == Status::ok);
    r.speaker.drain();
    r.clock.set(10000);
    r.speaker.poll();
    r.clock.set(20000);
    r.speaker.poll();
    r.device.pending = 480;
    r.clock.set(25000);
    r.speaker.poll();
    CHECK(r.device.clears == 0);
    CHECK(r.device.pending == 480);
    CHECK(r.events.count == 1);
    CHECK(r.events.values[0].transfer.result.status == Status::timed_out);
    CHECK(r.events.values[0].rendered.value == 240);
    r.clock.set(30000);
    r.speaker.poll();
    CHECK(r.device.pending == 960);
    r.device.pending = 0;
    r.speaker.poll();
    REQUIRE(r.events.count == 3);
    for (unsigned i = 1; i < 3; ++i) {
        CHECK(r.events.values[i].transfer.result.status == Status::ok);
        CHECK(r.events.values[i].rendered.value == 240);
    }
}

namespace {
void exercise_drift(unsigned ppm_factor, unsigned poll_ms = 5) {
    Rig r;
    Mic mic;
    REQUIRE(mic.open(MicToken::enable) == Status::ok);
    Capture in(r.pool, r.clock, mic);
    test::Events<hal::CapturedAudio> events;
    unsigned submitted = 0;
    auto loan = [&](std::uint16_t slot) {
        return in.capture(make_request(1, ++submitted, forever), buffer(slot), {16000},
                          events.receiver());
    };
    for (std::uint16_t slot = 0; slot < 4; ++slot) {
        REQUIRE(loan(slot) == Status::ok);
    }
    std::uint64_t produced = 0;
    int peak = 0;
    unsigned failures = 0;
    // Absolute frame counts retain fractional drift.
    for (std::uint64_t ms = poll_ms; ms <= 1800000; ms += poll_ms) {
        const auto frames = 48 * ms * ppm_factor / 1000000;
        mic.put(static_cast<int>(frames - produced) * 2);
        produced = frames;
        r.clock.set(ms * 1000);
        in.poll();
        peak = std::max(peak, mic.bytes);
        for (std::size_t i = 0; i < events.count; ++i) {
            const auto &event = events.values[i];
            if (event.transfer.result.status != Status::ok ||
                loan(event.transfer.buffer.slot) != Status::ok) {
                ++failures;
            }
        }
        events.count = 0;
        if (failures) {
            break;
        }
    }
    in.cancel({1});
    in.poll();
    CHECK(failures == 0);
    CHECK(peak < 960);
    CHECK(in.counts().host_frames == produced);
    CHECK(in.counts().core_frames == produced / 3);
    CHECK(in.counts().lost_frames == 0);
}
} // namespace

TEST_CASE("fast microphone stays bounded over thirty minutes") { exercise_drift(1000100); }
TEST_CASE("fast microphone catches up at ten millisecond polls") { exercise_drift(1000100, 10); }
TEST_CASE("slow microphone stays bounded over thirty minutes") { exercise_drift(999900); }

TEST_CASE("live output counts short device pulls only while running") {
    Rig r;
    Device device(48000, Pacing::device);
    REQUIRE(device.set_device_period(512, 48000));
    Playback out(r.pool, r.clock, device);
    device.pull(512);
    REQUIRE(out.play(make_request(1, 1, forever), block(0, 0), r.events.receiver()) == Status::ok);
    r.clock.set(10000);
    out.poll();
    CHECK(device.pull(512) == 32);
    CHECK(device.pull(512) == 512);
    out.poll();
    out.poll();
    CHECK(out.counts().device_underruns == 2);
    CHECK(out.counts().underruns == 3); // Two device pulls and one inserted silence block.
    out.cancel({1});
    device.pull(512);
    out.poll();
    CHECK(out.counts().device_underruns == 2);
}

namespace {
void exercise_period(unsigned rate, unsigned period, unsigned ppm_factor) {
    CAPTURE(rate);
    CAPTURE(period);
    Rig r;
    Device device(rate, Pacing::device);
    REQUIRE(device.set_device_period(static_cast<int>(period), static_cast<int>(rate)));
    Playback out(r.pool, r.clock, device);
    unsigned submitted = 0;
    auto loan = [&](std::uint16_t slot) {
        const unsigned first = submitted * 240;
        return out.play(make_request(1, ++submitted, forever), block(slot, first),
                        r.events.receiver());
    };
    const auto supply = period <= 1024 ? 4U : 7U;
    for (std::uint16_t slot = 0; slot < supply; ++slot) {
        REQUIRE(loan(slot) == Status::ok);
    }
    if (supply == 7) {
        CHECK(out.play(make_request(1, 8, forever), block(7, 7 * 240), r.events.receiver()) ==
              Status::busy);
        CHECK(r.pool.available({1, 7}));
    }
    out.poll();
    const auto quantum = rate / 100;
    CHECK(static_cast<unsigned>(device.pending) >= period + quantum);
    int peak = device.pending;
    unsigned pulls = 0, missing = 0, errors = 0;
    for (std::uint64_t ms = 1; ms <= 60000; ++ms) {
        r.clock.set(ms * 1000);
        if (rate * ms * ppm_factor / 1000000000 >= period * (pulls + 1)) {
            missing += static_cast<unsigned>(device.pull(static_cast<int>(period)));
            ++pulls;
        }
        out.poll();
        peak = std::max(peak, device.pending);
        for (std::size_t i = 0; i < r.events.count; ++i) {
            const auto &event = r.events.values[i];
            if (event.transfer.result.status != Status::ok ||
                loan(event.transfer.buffer.slot) != Status::ok) {
                ++errors;
            }
        }
        r.events.count = 0;
    }
    CHECK(pulls == static_cast<std::uint64_t>(rate) * 60 * ppm_factor / 1000000 / period);
    CHECK(out.counts().returned == pulls * period / quantum);
    out.cancel({1});
    out.poll();
    CHECK(errors == 0);
    CHECK(missing == 0);
    CHECK(static_cast<unsigned>(peak) < period + 2 * quantum);
    CHECK(out.counts().underruns == 0);
}

} // namespace

TEST_CASE("live output keeps a bounded reserve for fast device pulls") {
    exercise_period(48000, 512, 1000100);
}

TEST_CASE("live playback needs a known device period") {
    Rig r;
    Device device(48000, Pacing::device);
    Playback out(r.pool, r.clock, device);
    const auto play = [&] {
        return out.play(make_request(1, 1, forever), block(0, 0), r.events.receiver());
    };
    CHECK(play() == Status::unavailable);
    REQUIRE(device.set_device_period(512, 48000));
    CHECK(play() == Status::ok);
}

TEST_CASE("speaker reserve follows the granted device period") {
    Device device(48000, Pacing::device);
    CHECK_FALSE(device.set_device_period(0, 48000));
    CHECK_FALSE(device.set_device_period(512, 0));
    CHECK(device.set_device_period(2400, 48000));
    CHECK_FALSE(device.set_device_period(2401, 48000));
    CHECK_FALSE(device.set_device_period(2206, 44100));
    for (unsigned rate : {44100U, 48000U}) {
        for (unsigned period : {256U, 480U, 512U, 1024U, 2048U}) {
            exercise_period(rate, period, 1000000);
        }
    }
}
