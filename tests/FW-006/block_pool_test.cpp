#include "mikrobi/resources/block_pool.hpp"

#include <doctest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>

using namespace mikrobi::resources;

TEST_CASE("packet and PCM pools return 1000 transfers") {
    PacketPool<64, 4, 1> packets;
    PcmPool<160, 4> pcm;
    decltype(packets)::Storage packet_storage{};
    decltype(pcm)::Storage pcm_storage{};
    REQUIRE(packets.initialize(&packet_storage));
    REQUIRE(pcm.initialize(&pcm_storage));
    for (std::int16_t frame = 0; frame < 1000; ++frame) {
        const auto packet = packets.try_claim(BlockUse::media);
        const auto samples = pcm.try_claim(BlockUse::media);
        REQUIRE(packets.get(packet) != nullptr);
        REQUIRE(pcm.get(samples) != nullptr);
        packets.get(packet)->front() = static_cast<std::uint8_t>(frame);
        pcm.get(samples)->back() = frame;
        const auto consumer = samples;
        CHECK(pcm.get(consumer)->back() == frame);
        REQUIRE(pcm.release(consumer));
        REQUIRE(packets.release(packet));
    }
    CHECK(pcm.counts().free == 4);
    CHECK(packets.counts().free == 4);
    CHECK(packets.counts().control_free == 1);
}

TEST_CASE("media exhaustion preserves control credits") {
    PacketPool<8, 3, 1> pool;
    decltype(pool)::Storage storage{};
    REQUIRE(pool.initialize(&storage));
    const auto first = pool.try_claim(BlockUse::media);
    const auto second = pool.try_claim(BlockUse::media);
    REQUIRE(first);
    REQUIRE(second);
    CHECK_FALSE(pool.try_claim(BlockUse::media));
    CHECK(pool.counts().control_free == 1);
    const auto abort = pool.try_claim(BlockUse::control);
    REQUIRE(abort);
    CHECK(pool.counts().owned == 3);
    CHECK_FALSE(pool.try_claim(BlockUse::control));
    REQUIRE(pool.release(abort));
    CHECK_FALSE(pool.try_claim(BlockUse::media));
    CHECK(pool.counts().control_free == 1);
    REQUIRE(pool.release(first));
    REQUIRE(pool.release(second));
    CHECK(pool.counts().free == 3);
}

TEST_CASE("stale block handles cannot return a reused slot") {
    PcmPool<8, 1> pool;
    decltype(pool)::Storage storage{};
    REQUIRE(pool.initialize(&storage));
    const auto old = pool.try_claim(BlockUse::media);
    REQUIRE(old);
    REQUIRE(pool.release(old));
    CHECK_FALSE(pool.release(old));
    const auto current = pool.try_claim(BlockUse::media);
    REQUIRE(current);
    CHECK(current.index == old.index);
    CHECK(current.generation > old.generation);
    const auto &read_only = pool;
    CHECK(read_only.get(old) == nullptr);
    CHECK(read_only.get(current) == pool.get(current));
    CHECK_FALSE(pool.release(old));
    CHECK(pool.counts().owned == 1);
    REQUIRE(pool.release(current));
}

TEST_CASE("failed backing allocation leaves the pool retryable") {
    PacketPool<8, 2, 1> pool;
    decltype(pool)::Storage storage{};
    decltype(pool)::Storage other{};
    CHECK_FALSE(pool.initialize(nullptr));
    CHECK_FALSE(pool.try_claim(BlockUse::control));
    REQUIRE(pool.initialize(&storage));
    const auto block = pool.try_claim(BlockUse::control);
    REQUIRE(block);
    CHECK_FALSE(pool.initialize(&other));
    CHECK(pool.get(block) == &storage[block.index]);
    REQUIRE(pool.release(block));
}

TEST_CASE("seeded pool ownership matches a reference model") {
    PacketPool<8, 6, 2> pool;
    decltype(pool)::Storage storage{};
    REQUIRE(pool.initialize(&storage));
    std::array<bool, 6> occupied{};
    std::array<BlockHandle, 6> latest{};
    constexpr unsigned seed = 0x006CAFE;
    std::mt19937 random(seed);
    for (unsigned step = 0; step < 5000; ++step) {
        CAPTURE(seed);
        CAPTURE(step);
        const unsigned action = random() % 3;
        const std::size_t index = random() % occupied.size();
        if (action == 0) {
            CHECK(pool.release(latest[index]) == occupied[index]);
            occupied[index] = false;
        } else {
            const auto use = action == 1 ? BlockUse::media : BlockUse::control;
            const std::size_t start = use == BlockUse::media ? 2 : 0;
            auto expected = start;
            while (expected < occupied.size() && occupied[expected]) {
                ++expected;
            }
            const auto handle = pool.try_claim(use);
            REQUIRE(static_cast<bool>(handle) == (expected < occupied.size()));
            if (handle) {
                REQUIRE(handle.index == expected);
                CHECK(handle.generation == latest[expected].generation + 1U);
                latest[expected] = handle;
                occupied[expected] = true;
            }
        }
        const auto owned =
            static_cast<std::size_t>(std::count(occupied.begin(), occupied.end(), true));
        const auto counts = pool.counts();
        CHECK(counts.owned == owned);
        CHECK(counts.free == occupied.size() - owned);
        CHECK(counts.control_free == (occupied[0] ? 0U : 1U) + (occupied[1] ? 0U : 1U));
    }
}
