#ifndef MIKROBI_TESTS_FW022_RIG_HPP
#define MIKROBI_TESTS_FW022_RIG_HPP

#include "device.hpp"

#include <doctest.h>

#include <cstdint>
#include <type_traits>

namespace mikrobi::test {
using namespace mikrobi::audio;
inline constexpr PlaybackStream first{{1}, 2}, second{{2}, 4};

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

} // namespace mikrobi::test

#endif
