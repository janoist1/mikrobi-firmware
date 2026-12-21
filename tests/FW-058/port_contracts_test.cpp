#include <doctest.h>

#include <limits>
#include <type_traits>

#include "fakes/audio.hpp"
#include "mikrobi/hal/ble_central.hpp"
#include "mikrobi/hal/display.hpp"
#include "mikrobi/hal/network.hpp"
#include "mikrobi/hal/wake_inference.hpp"

namespace {
using namespace mikrobi::hal;
using namespace mikrobi::test;

using Connect = Status (Network::*)(Request, const TlsEndpoint &, Receiver<ConnectResult>) noexcept;
using Disconnect = Status (BleCentral::*)(Request, Generation, Receiver<Completion>) noexcept;
static_assert(std::is_same_v<decltype(&Network::connect), Connect>);
static_assert(std::is_same_v<decltype(&BleCentral::disconnect), Disconnect>);
static_assert(std::is_same_v<decltype(WakeResult::detector), WakeDetector>);
static_assert(sizeof(WakeDetector) == 1);
} // namespace

TEST_CASE("wake result preserves detector identity and defaults to no hit") {
    constexpr WakeResult miss{};
    constexpr WakeResult a{{}, WakeDetector::model_a, {16}};
    constexpr WakeResult b{{}, WakeDetector::model_b, {16}};
    CHECK(miss.detector == WakeDetector::none);
    CHECK(a.detector != WakeDetector::none);
    CHECK(b.detector != WakeDetector::none);
    CHECK(a.detector != b.detector);
}

TEST_CASE("network connect result distinguishes full and resumed TLS") {
    constexpr ConnectResult pending{};
    constexpr ConnectResult full{{{}, Status::ok}, TlsResumption::full};
    constexpr ConnectResult resumed{{{}, Status::ok}, TlsResumption::resumed};
    CHECK(pending.resumption == TlsResumption::unknown);
    CHECK(full.resumption != resumed.resumption);
    CHECK(resumed.resumption != TlsResumption::unknown);
    CHECK(full.resumption != TlsResumption::unknown);
}

TEST_CASE("audio and display contracts check exact bounded extents") {
    constexpr auto max_bytes = std::numeric_limits<std::uint32_t>::max();
    constexpr auto max_frames = std::numeric_limits<std::uint64_t>::max();
    CHECK(pcm16_extent_matches(0, {0}));
    CHECK(pcm16_extent_matches(16, {8}));
    CHECK_FALSE(pcm16_extent_matches(15, {7}));
    CHECK_FALSE(pcm16_extent_matches(0, {max_frames / 2 + 1}));
    AudioBlock block{{{1, 0}, 16}, {0}, {8}, {16'000}};
    CHECK(block.valid_extent());
    ++block.frames.value;
    CHECK_FALSE(block.valid_extent());
    block.frames = {0};
    block.pcm.bytes = 0;
    CHECK_FALSE(block.valid_extent());

    DisplayStrip strip{{{1, 0}, 14}, 0, 0, 3, 2, 8};
    CHECK(strip.valid_extent());
    --strip.pixels.bytes;
    CHECK_FALSE(strip.valid_extent());
    strip.pixels.bytes = max_bytes;
    strip.stride_bytes = 5;
    CHECK_FALSE(strip.valid_extent());
    strip.stride_bytes = max_bytes;
    CHECK_FALSE(strip.valid_extent());
    strip.height = 0;
    CHECK_FALSE(strip.valid_extent());
    strip.height = 1;
    strip.width = 0;
    CHECK_FALSE(strip.valid_extent());
}

TEST_CASE("capture and playback fake counts match their PCM extents") {
    AudioFixture fixture;
    PlaybackFake speaker{fixture.pool, fixture.clock};
    Events<PlayedAudio> played;
    const auto request = make_request(1, 1, 10);
    Buffer odd = fixture.pool.buffer(0);
    --odd.bytes;
    CHECK(fixture.capture.capture(request, odd, {16'000}, fixture.events.receiver()) ==
          Status::invalid);
    REQUIRE(fixture.submit(request, 0) == Status::ok);
    fixture.capture.complete(request.operation, {0});
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 1);
    const auto &capture = fixture.events.values[0];
    CHECK(pcm16_extent_matches(capture.transfer.bytes, capture.frames));
    const AudioBlock input{fixture.pool.buffer(0), {0}, capture.frames, {16'000}};
    REQUIRE(speaker.play(request, input, played.receiver()) == Status::ok);
    speaker.complete(request.operation);
    speaker.poll();
    REQUIRE(played.count == 1);
    CHECK(pcm16_extent_matches(played.values[0].transfer.bytes, played.values[0].rendered));
}
