#include <doctest.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include "../FW-058/fakes/audio.hpp"
#include "audio/wav.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::audio;
using Bytes = std::vector<std::uint8_t>;

void put(Bytes &bytes, std::size_t offset, std::uint32_t value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
        bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
    }
}

// Disposable RIFF writer confined to the synthetic test binary. Allocate once
// and hand the resulting memory file to the capture port without filesystem I/O.
class SyntheticWav final : public Output {
  public:
    SyntheticWav(unsigned rate, unsigned frames, unsigned channels = 1)
        : Output(rate),
          bytes{'R', 'I', 'F', 'F', 0,  0, 0,   0,   'W', 'A', 'V', 'E', 'f', 'm', 't',
                ' ', 16,  0,   0,   0,  1, 0,   0,   0,   0,   0,   0,   0,   0,   0,
                0,   0,   0,   0,   16, 0, 'd', 'a', 't', 'a', 0,   0,   0,   0} {
        const auto size = frames * channels * 2;
        bytes.resize(44 + size);
        put(bytes, 4, size + 36);
        put(bytes, 22, channels, 2);
        put(bytes, 24, rate);
        put(bytes, 28, rate * channels * 2);
        put(bytes, 32, channels * 2, 2);
        put(bytes, 40, size);
    }
    bool write(const Block &samples, unsigned frames) noexcept override {
        if (frames * 2 > bytes.size() - offset) {
            return false;
        }
        for (unsigned i = 0; i < frames; ++i) {
            put(bytes, offset, static_cast<std::uint16_t>(samples[i]), 2);
            offset += 2;
        }
        return true;
    }
    int queued(bool) noexcept override { return 0; }
    bool flush() noexcept override { return true; }
    Bytes bytes;
    std::size_t offset = 44;
};

} // namespace

TEST_CASE("reject malformed RIFF sizes formats and alignment") {
    const SyntheticWav valid(44100, 7);
    const auto &bytes = valid.bytes;
    CHECK(Wav(nullptr, 44).rate() == 0);
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        CHECK(Wav(bytes.data(), n).rate() == 0);
    }
    for (auto offset : {0, 4, 8, 12, 16, 20, 22, 24, 28, 32, 34, 36, 40}) {
        auto bad = bytes;
        put(bad, static_cast<unsigned>(offset), UINT32_MAX);
        CHECK(Wav(bad.data(), bad.size()).rate() == 0);
    }
    for (auto offset : {20U, 22U, 32U, 34U}) {
        auto bad = bytes;
        put(bad, offset, 3, 2);
        CHECK(Wav(bad.data(), bad.size()).rate() == 0);
    }
    for (std::size_t n = 12; n < bytes.size(); ++n) {
        Bytes truncated(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n));
        put(truncated, 4, static_cast<unsigned>(n - 8));
        CHECK(Wav(truncated.data(), n).rate() == 0);
    }
    auto duplicate = bytes;
    duplicate.insert(duplicate.end(), bytes.begin() + 36, bytes.end());
    put(duplicate, 4, 72);
    CHECK(Wav(duplicate.data(), duplicate.size()).rate() == 0);
    auto odd = bytes;
    put(odd, 40, 13);
    CHECK(Wav(odd.data(), odd.size()).rate() == 0);
    auto extra = bytes;
    extra.insert(extra.begin() + 36, {'J', 'U', 'N', 'K', 1, 0, 0, 0, 42, 0});
    put(extra, 4, 60);
    CHECK(Wav(extra.data(), extra.size()).rate() == 44100);
    extra.erase(extra.begin() + 45);
    put(extra, 4, 59);
    CHECK(Wav(extra.data(), extra.size()).rate() == 0);
    auto oversized = bytes;
    put(oversized, 40, 0xfffffffeU);
    CHECK(Wav(oversized.data(), oversized.size()).rate() == 0);
}

TEST_CASE("stereo partial EOF preserves the valid prefix") {
    for (unsigned rate : {44100U, 48000U}) {
        const auto full = rate / 100;
        const auto tail = rate / 200;
        SyntheticWav wav(rate, full + tail, 2);
        for (unsigned i = 0; i < full + tail; ++i) {
            put(wav.bytes, 44 + 4 * i, 16000, 2);
            put(wav.bytes, 46 + 4 * i, static_cast<std::uint16_t>(-8000), 2);
        }
        Wav source(wav.bytes.data(), wav.bytes.size());
        Pool pool;
        SteppedClock clock;
        Capture port(pool, clock, source);
        test::Events<hal::CapturedAudio> events;
        for (std::uint16_t i = 0; i < 3; ++i) {
            pool.samples({1, i}).fill(123);
            REQUIRE(port.capture(test::make_request(1, i + 1U, UINT64_MAX), {{1, i}, 320}, {16000},
                                 events.receiver()) == Status::ok);
        }
        clock.step();
        port.poll();
        CHECK(events.count == 1);
        clock.step();
        port.poll();
        clock.step();
        port.poll();
        REQUIRE(events.count == 3);
        CHECK(events.values[0].frames.value == 160);
        const auto &last = events.values[1];
        CHECK(last.first.value == 160);
        CHECK(last.frames.value == 80);
        CHECK(last.transfer.bytes == 160);
        CHECK(pool.samples({1, 1})[79] == 4000);
        CHECK(pool.samples({1, 1})[80] == 123);
        CHECK(events.values[2].transfer.result.status == Status::io_error);
        CHECK(events.values[2].transfer.bytes == 0);
        CHECK(port.counts().short_reads == 1);
        CHECK(port.state() == State::idle);
    }
}

namespace {
void play_signal(SyntheticWav &wav, unsigned rate) {
    Pool pool;
    SteppedClock clock;
    Playback port(pool, clock, wav);
    auto &samples = pool.samples({1, 0});
    for (unsigned tick = 0; tick < 1000; ++tick) {
        test::Events<hal::PlayedAudio> events;
        for (unsigned i = 0; i < 240; ++i) {
            samples[i] =
                tick == 0 ? (i == 0 ? 24000 : 0)
                          : static_cast<std::int16_t>(12000 * std::sin(i * 6.283185307179586 / 24));
        }
        const hal::AudioBlock block{{{1, 0}, 480}, {tick * 240}, {240}, {24000}};
        REQUIRE(port.play(test::make_request(1, tick + 1, UINT64_MAX), block, events.receiver()) ==
                Status::ok);
        if (tick == 999) {
            port.drain();
        }
        clock.step();
        port.poll();
        REQUIRE(events.count == 1);
        REQUIRE(events.values[0].rendered.value == 240);
    }
    CHECK(port.state() == State::idle);
    CHECK(port.counts().core_frames == 240000);
    CHECK(port.counts().host_frames == rate * 10);
    CHECK(wav.offset == wav.bytes.size());
}

} // namespace

TEST_CASE("ten second tone and impulse loopback keeps both clocks") {
    for (unsigned rate : {44100U, 48000U}) {
        SyntheticWav wav(rate, rate * 10);
        play_signal(wav, rate);
        Wav source(wav.bytes.data(), wav.bytes.size());
        Pool pool;
        SteppedClock clock;
        Capture port(pool, clock, source);
        for (unsigned tick = 0; tick < 1000; ++tick) {
            test::Events<hal::CapturedAudio> events;
            REQUIRE(port.capture(test::make_request(1, tick + 1, UINT64_MAX), {{1, 0}, 320},
                                 {16000}, events.receiver()) == Status::ok);
            if (tick == 999) {
                port.drain();
            }
            clock.step();
            port.poll();
            REQUIRE(events.count == 1);
            REQUIRE(events.values[0].first.value == 160 * tick);
            REQUIRE(events.values[0].frames.value == 160);
            const auto &pcm = pool.samples({1, 0});
            if (tick == 0) {
                CHECK(pcm[0] >= 15999);
                CHECK(pcm[1] == 0);
            } else {
                for (unsigned i = 0; i < 160; ++i) {
                    const auto ideal = 12000 * std::sin(i * 6.283185307179586 / 16);
                    REQUIRE(std::abs(pcm[i] - ideal) < 1500);
                }
            }
        }
        CHECK(port.counts().core_frames == 160000);
        CHECK(port.counts().host_frames == 10 * rate);
        CHECK(port.state() == State::idle);
    }
}

TEST_CASE("WAV rewinds on restart after cancel and exhaustion") {
    SyntheticWav wav(16000, 320);
    put(wav.bytes, 44, 1234, 2);
    put(wav.bytes, 44 + 320, 5678, 2);
    Wav input(wav.bytes.data(), wav.bytes.size());
    Block samples{};
    REQUIRE(input.start());
    CHECK(input.read(samples) == 160);
    input.stop();
    REQUIRE(input.start());
    CHECK(input.read(samples) == 160);
    CHECK(samples[0] == 1234);
    CHECK(input.read(samples) == 160);
    CHECK(samples[0] == 5678);
    CHECK(input.read(samples) == 0);
    input.stop();
    REQUIRE(input.start());
    CHECK(input.read(samples) == 160);
    CHECK(samples[0] == 1234);
}
