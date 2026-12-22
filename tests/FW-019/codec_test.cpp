#include "mikrobi/opus/codec.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <type_traits>

#include <doctest.h>
#include <opus.h>

#include "allocation.hpp"

namespace {
using namespace mikrobi::opus;
namespace hal = mikrobi::hal;
using hal::Status;
constexpr auto up = Direction::up;
constexpr auto down = Direction::down;
constexpr hal::Generation one{1};
static_assert(!std::is_copy_constructible_v<Storage> && !std::is_move_constructible_v<Codec>);

struct Measures final : Meter, hal::MonotonicClock {
    std::uint64_t time{};
    mutable std::uint64_t cpu{};
    std::uint32_t peak = 100;
    hal::MonotonicTime now() const noexcept override { return {time}; }
    Usage read() const noexcept override {
        cpu += 13;
        return {cpu, peak};
    }
};

struct Robot {
    Storage storage;
    Measures measures;
    Codec codec;
    Output out{};
    explicit Robot(const Profile &profile = {}) : codec(storage, measures, measures, profile) {}
    void open(hal::Generation generation = one) {
        REQUIRE(codec.open(up, generation) == Status::ok);
        REQUIRE(codec.open(down, generation) == Status::ok);
    }
    void run(Direction expected, unsigned playable = 0) {
        REQUIRE(codec.step({playable}, out) == Status::ok);
        REQUIRE(out.direction == expected);
    }
};

hal::AudioBlock block(unsigned samples, unsigned first = 0) {
    return {{{}, samples * 2}, {first}, {samples}, {16000}};
}

template <std::size_t N> std::array<std::int16_t, N> signal() {
    std::array<std::int16_t, N> pcm{};
    for (int i = 0; i < static_cast<int>(N); ++i) {
        pcm[static_cast<unsigned>(i)] = static_cast<std::int16_t>((i % 73 - 36) * 500);
    }
    return pcm;
}

template <typename T> std::uint32_t digest(const T &data, unsigned count) {
    std::uint32_t hash = 2166136261U;
    for (unsigned i = 0; i < count; ++i) {
        hash = (hash ^ static_cast<std::uint16_t>(data[i])) * 16777619U;
    }
    return hash;
}

Packet reference(unsigned ms, Application mode = Application::audio) {
    alignas(std::max_align_t) unsigned char storage[16384]{};
    REQUIRE(opus_encoder_get_size(1) <= static_cast<int>(sizeof(storage)));
    auto *encoder = reinterpret_cast<OpusEncoder *>(storage);
    const auto app = mode == Application::audio ? OPUS_APPLICATION_AUDIO : OPUS_APPLICATION_VOIP;
    REQUIRE(opus_encoder_init(encoder, 24000, 1, app) == OPUS_OK);
    REQUIRE(opus_encoder_ctl(encoder, OPUS_SET_BITRATE(24000)) == OPUS_OK);
    REQUIRE(opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(4)) == OPUS_OK);
    Packet result;
    const auto bytes = opus_encode(encoder, signal<1440>().data(), static_cast<int>(24 * ms),
                                   result.data.data(), 512);
    REQUIRE(bytes > 0);
    result.bytes = static_cast<unsigned>(bytes);
    return result;
}

std::uint32_t decode_upload(const Packet &packet, unsigned samples) {
    alignas(std::max_align_t) unsigned char storage[20480]{};
    REQUIRE(opus_decoder_get_size(1) <= static_cast<int>(sizeof(storage)));
    auto *decoder = reinterpret_cast<OpusDecoder *>(storage);
    REQUIRE(opus_decoder_init(decoder, 16000, 1) == OPUS_OK);
    Capture decoded;
    REQUIRE(opus_decode(decoder, packet.data.data(), static_cast<int>(packet.bytes), decoded.data(),
                        960, 0) == static_cast<int>(samples));
    return digest(decoded, samples);
}

} // namespace

TEST_CASE("directional fixed point goldens cover Audio and VoIP") {
    struct Golden {
        unsigned ms{};
        Application mode{};
        std::uint32_t payload{}, capture{}, playback{};
    };
    // First sawtooth after init, independently generated with the pinned C API.
    for (const auto &g : {Golden{20, Application::audio, 2951403405U, 2121172954U, 464843026U},
                          Golden{40, Application::audio, 2337139173U, 3486018181U, 2366063014U},
                          Golden{60, Application::audio, 509021276U, 1188404268U, 2903527375U},
                          Golden{20, Application::voip, 1026319751U, 2077861226U, 3206045409U},
                          Golden{40, Application::voip, 469865303U, 3618598581U, 2993454322U},
                          Golden{60, Application::voip, 643215226U, 1660990502U, 3781189752U}}) {
        Robot r({g.ms, g.ms, 512, g.mode});
        r.open();
        REQUIRE(r.codec.upload(one, block(16 * g.ms), signal<960>()) == Status::ok);
        r.run(up);
        CHECK(r.out.valid.value == 16 * g.ms);
        CHECK_FALSE(r.out.padded);
        CHECK(digest(r.out.packet.data, r.out.packet.bytes) == g.payload);
        CHECK(decode_upload(r.out.packet, 16 * g.ms) == g.capture);
        REQUIRE(r.codec.download(one, reference(g.ms, g.mode), false) == Status::ok);
        r.run(down);
        CHECK(r.out.valid.value == 24 * g.ms);
        CHECK(digest(r.out.pcm, 24 * g.ms) == g.playback);
    }
}

TEST_CASE("VBR respects the negotiated ceiling under load") {
    for (auto cap : {512U, 1275U}) {
        Robot r({60, 20, cap, Application::audio, 128000, 5});
        r.open();
        unsigned smallest = 1276;
        unsigned largest = 0;
        for (unsigned i = 0; i < 12; ++i) {
            REQUIRE(r.codec.upload(one, block(960), i < 6 ? Capture{} : signal<960>()) ==
                    Status::ok);
            r.run(up);
            smallest = std::min(smallest, r.out.packet.bytes);
            largest = std::max(largest, r.out.packet.bytes);
        }
        CHECK(smallest > 0);
        CHECK(smallest < largest);
        CHECK(largest <= cap);
        CHECK(largest == r.codec.counters(up).peak_packet_bytes);
        if (cap > 512) {
            CHECK(largest > 512);
        }
    }
}

TEST_CASE("bad profiles and PCM extents never claim a frame") {
    for (auto p : {Profile{10}, Profile{20, 80}, Profile{20, 20, 511}, Profile{20, 20, 1276},
                   Profile{20, 20, 512, Application::voip, 24000, 6}}) {
        Robot bad(p);
        CHECK(bad.codec.open(up, one) == Status::invalid);
        CHECK(bad.codec.open(down, one) == Status::invalid);
    }
    Robot r;
    CHECK(r.codec.open(up, {}) == Status::invalid);
    r.open();
    auto odd = block(320);
    odd.pcm.bytes--;
    auto wrong = block(320);
    wrong.rate.hz = 24000;
    for (auto b : {odd, wrong, block(321), block(0)}) {
        CHECK(r.codec.upload(one, b, {}) == Status::invalid);
    }
    CHECK(r.codec.depth(up) == 0);
    CHECK(r.codec.upload(one, block(320), {}) == Status::ok);
}

TEST_CASE("short upload pads only the suffix and seals the stream") {
    Robot r;
    r.open();
    auto input = signal<960>();
    // A previous stream left nonzero samples in this slot.
    REQUIRE(r.codec.upload(one, block(320), input) == Status::ok);
    REQUIRE(r.codec.open(up, {2}) == Status::ok);
    REQUIRE(r.codec.upload({2}, block(123, 320), input) == Status::ok);
    CHECK(r.codec.upload({2}, block(320), input) == Status::invalid);
    r.run(up);
    CHECK(r.out.padded);
    CHECK(r.out.first.value == 320);
    CHECK(r.out.valid.value == 123);
    const auto padded = r.out.packet;
    std::fill(input.begin() + 123, input.end(), 0);
    REQUIRE(r.codec.open(up, {3}) == Status::ok);
    REQUIRE(r.codec.upload({3}, block(320), input) == Status::ok);
    r.run(up);
    CHECK_FALSE(r.out.padded);
    CHECK(padded.bytes == r.out.packet.bytes);
    CHECK(std::equal(padded.data.begin(), padded.data.begin() + padded.bytes,
                     r.out.packet.data.begin()));
}

TEST_CASE("padded download waits for the exclusive end and trims playback") {
    Robot r;
    r.open();
    const auto packet = reference(20);
    REQUIRE(r.codec.download(one, packet, false) == Status::ok);
    REQUIRE(r.codec.download(one, packet, true) == Status::ok);
    r.run(down);
    CHECK(r.out.valid.value == 480);
    CHECK(r.codec.step({}, r.out) == Status::unavailable);
    CHECK(r.out.valid.value == 0);
    CHECK(r.codec.finish({2}, {481}) == Status::stale);
    CHECK(r.codec.finish(one, {481}) == Status::ok);
    r.run(down);
    const auto audio = r.out.playback({7, 3});
    CHECK(audio.valid_extent());
    CHECK(audio.rate.hz == 24000);
    CHECK(audio.first.value == 480);
    CHECK(audio.frames.value == 1);
    CHECK(audio.pcm.bytes == 2);
    CHECK(audio.pcm.handle == hal::BufferHandle{7, 3});
    CHECK(r.out.padded);
    CHECK(r.codec.download(one, packet, false) == Status::corrupt);
}

TEST_CASE("bad padded boundaries and trailing packets retire download") {
    const auto packet = reference(20);
    for (unsigned end : {0U, 480U, 481U}) {
        Robot r;
        r.open();
        REQUIRE(r.codec.download(one, packet, true) == Status::ok);
        CHECK(r.codec.finish(one, {end}) == Status::corrupt);
        CHECK(r.codec.depth(down) == 0);
        CHECK(r.codec.finish(one, {1}) == Status::stale);
    }
    Robot r;
    r.open();
    REQUIRE(r.codec.download(one, packet, true) == Status::ok);
    CHECK(r.codec.download(one, packet, false) == Status::corrupt);
    CHECK(r.codec.step({}, r.out) == Status::unavailable);
}

TEST_CASE("malformed packets purge only the live decoder epoch") {
    const auto good = reference(20);
    // 0x02 is a truncated two-frame VBR length field with a plausible total duration.
    for (const auto &bad : {Packet{}, Packet{{0}, 513}, Packet{{0x0c}, 1}, Packet{{0x02}, 1},
                            Packet{{0x03, 0}, 2}, reference(40)}) {
        Robot r;
        r.open();
        REQUIRE(r.codec.download(one, good, false) == Status::ok);
        r.run(down);
        REQUIRE(r.codec.download(one, good, false) == Status::ok);
        REQUIRE(r.codec.upload(one, block(320), {}) == Status::ok);
        CHECK(r.codec.download(one, bad, false) == Status::corrupt);
        CHECK(r.codec.depth(down) == 0);
        CHECK(r.codec.counters(down).errors == 1);
        CHECK(r.codec.download(one, good, false) == Status::stale);
        r.run(up);
        REQUIRE(r.codec.open(down, {2}) == Status::ok);
        REQUIRE(r.codec.download({2}, good, false) == Status::ok);
        CHECK(r.codec.download(one, bad, false) == Status::stale);
        r.run(down);
        CHECK(digest(r.out.pcm, 480) == 464843026U);
    }
}

TEST_CASE("TOC only and multi frame packets obey total duration") {
    Robot r;
    r.open();
    for (auto p : {Packet{{0x08}, 1}, Packet{{0x01}, 1}}) {
        REQUIRE(r.codec.download(one, p, false) == Status::ok);
        r.run(down);
        CHECK(r.out.valid.value == 480);
    }
    CHECK(r.codec.finish(one, {960}) == Status::ok);
}

TEST_CASE("bounded queues preserve FIFO through flood and wrap") {
    for (auto ms : {20U, 40U, 60U}) {
        Robot r({ms, ms});
        r.open();
        const auto packet = reference(ms);
        for (unsigned round = 0; round < 5; ++round) {
            for (unsigned i = 0; i < 80 / ms; ++i) {
                REQUIRE(r.codec.upload(one, block(16 * ms, i * ms * 16), {}) == Status::ok);
            }
            for (unsigned i = 0; i < 240 / ms; ++i) {
                REQUIRE(r.codec.download(one, packet, false) == Status::ok);
            }
            CHECK(r.codec.upload(one, block(1), {}) == Status::busy);
            CHECK(r.codec.download(one, packet, true) == Status::busy);
            for (unsigned i = 0; i < 240 / ms; ++i) {
                r.run(down);
                CHECK(r.out.first.value == (round * 240 + i * ms) * 24);
            }
            for (unsigned i = 0; i < 80 / ms; ++i) {
                r.run(up);
                CHECK(r.out.first.value == i * ms * 16);
            }
        }
        CHECK(r.codec.counters(up).full == 5);
        CHECK(r.codec.counters(down).full == 5);
        CHECK(r.codec.counters(up).peak_depth == 80 / ms);
        CHECK(r.codec.counters(down).peak_depth == 240 / ms);
    }
}

TEST_CASE("priority switches at forty milliseconds and meters both lanes") {
    Robot r({20, 60});
    r.open();
    const auto packet = reference(60);
    REQUIRE(r.codec.upload(one, block(320), {}) == Status::ok);
    for (int i = 0; i < 3; ++i) {
        REQUIRE(r.codec.download(one, packet, false) == Status::ok);
    }
    r.measures.time = 71;
    r.run(down, 959);
    r.measures.peak = 84;
    r.run(down, 0);
    r.measures.time = 73;
    r.run(up, 960);
    r.run(down, 960);
    const auto &d = r.codec.counters(down);
    CHECK(d.packets == 3);
    CHECK(d.max_age_us == 73);
    CHECK(d.cpu_us == 39);
    CHECK(d.max_cpu_us == 13);
    CHECK(d.peak_stack_bytes == 100);
    CHECK(d.longest_burst == 2);
    CHECK(d.peak_packet_bytes == packet.bytes);
    CHECK(r.codec.counters(up).max_age_us == 73);
    CHECK(r.codec.counters(up).cpu_us == 13);
    CHECK(r.codec.counters(up).peak_stack_bytes == 84);
}

TEST_CASE("crossed cancels fence held work and leave newer generations alone") {
    Robot r;
    r.open();
    const auto packet = reference(20);
    REQUIRE(r.codec.download(one, packet, true) == Status::ok);
    REQUIRE(r.codec.upload(one, block(320), {}) == Status::ok);
    r.codec.cancel(down, {3});
    CHECK(r.codec.open(down, {3}) == Status::stale);
    CHECK(r.codec.finish(one, {1}) == Status::stale);
    CHECK(r.codec.depth(down) == 0);
    r.run(up);
    REQUIRE(r.codec.upload(one, block(320), {}) == Status::ok);
    r.codec.cancel(up, one);
    CHECK(r.codec.depth(up) == 0);
    CHECK(r.codec.upload(one, block(320), {}) == Status::stale);
    CHECK(r.codec.step({}, r.out) == Status::unavailable);
    CHECK(r.out.packet.bytes == 0);
    CHECK(r.out.generation.value == 0);
    for (std::uint64_t i = 4; i < 12; ++i) {
        r.open({i});
        REQUIRE(r.codec.upload({i}, block(320), signal<960>()) == Status::ok);
        REQUIRE(r.codec.download({i}, packet, false) == Status::ok);
        r.codec.cancel(up, {i - 1});
        r.codec.cancel(down, {i - 1});
        CHECK(r.codec.open(up, {i}) == Status::stale);
        r.run(down);
        CHECK(r.out.generation.value == i);
        CHECK(digest(r.out.pcm, 480) == 464843026U);
        r.run(up);
        CHECK(r.out.generation.value == i);
        CHECK(digest(r.out.packet.data, r.out.packet.bytes) == 2951403405U);
        REQUIRE(r.codec.download({i}, packet, true) == Status::ok);
        REQUIRE(r.codec.upload({i}, block(1), {}) == Status::ok);
    }
}

TEST_CASE("independent owners copy inputs and release storage on destruction") {
    Storage storage;
    Measures measures;
    Output out{};
    Robot peer;
    peer.open();
    for (unsigned i = 0; i < 2; ++i) {
        Codec codec(storage, measures, measures);
        REQUIRE(codec.open(up, one) == Status::ok);
        REQUIRE(codec.open(down, one) == Status::ok);
        auto pcm = signal<960>();
        auto packet = reference(20);
        REQUIRE(codec.upload(one, block(320), pcm) == Status::ok);
        REQUIRE(codec.download(one, packet, false) == Status::ok);
        pcm.fill(0);
        packet.data.fill(0);
        REQUIRE(peer.codec.upload(one, block(320), pcm) == Status::ok);
        peer.run(up);
        REQUIRE(codec.step({}, out) == Status::ok);
        CHECK(digest(out.pcm, 480) == 464843026U);
        REQUIRE(codec.step({}, out) == Status::ok);
        CHECK(digest(out.packet.data, out.packet.bytes) == 2951403405U);
        REQUIRE(codec.upload(one, block(1), pcm) == Status::ok);
    }
    CHECK(peer.codec.counters(up).packets == 2);
}

TEST_CASE("full download still validates media and fences without wrap") {
    Robot r;
    constexpr hal::Generation last{UINT64_MAX};
    r.open(last);
    auto packet = reference(20);
    REQUIRE(opus_packet_pad(packet.data.data(), static_cast<int>(packet.bytes), 512) == OPUS_OK);
    packet.bytes = 512;
    for (unsigned i = 0; i < 12; ++i) {
        REQUIRE(r.codec.download(last, packet, false) == Status::ok);
    }
    packet.bytes = 513;
    CHECK(r.codec.download(last, packet, false) == Status::corrupt);
    CHECK(r.codec.depth(down) == 0);
    CHECK(r.codec.open(down, one) == Status::stale);
    CHECK(r.codec.open(down, last) == Status::stale);
    CHECK(r.codec.upload(last, block(320, UINT32_MAX - 319), {}) == Status::invalid);
    CHECK(r.codec.upload(last, block(320, UINT32_MAX - 320), {}) == Status::ok);
    r.run(up);
    CHECK(r.out.first.value == UINT32_MAX - 320);
}

TEST_CASE("steady encode decode and reopen allocate nothing") {
    Robot r;
    const auto packet = reference(20);
    const auto before = mikrobi::test::allocation_count();
    bool success = true;
    for (std::uint64_t i = 1; i < 5; ++i) {
        success =
            success && r.codec.open(up, {i}) == Status::ok && r.codec.open(down, {i}) == Status::ok;
        for (int j = 0; j < 20; ++j) {
            success = success && r.codec.upload({i}, block(320), signal<960>()) == Status::ok &&
                      r.codec.download({i}, packet, false) == Status::ok &&
                      r.codec.step({}, r.out) == Status::ok &&
                      r.codec.step({}, r.out) == Status::ok;
        }
    }
    const auto after = mikrobi::test::allocation_count();
    CHECK(success);
    CHECK(before == after);
}
