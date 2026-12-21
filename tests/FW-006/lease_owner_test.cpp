#include "lease_fixtures.hpp"

#include <doctest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>

using namespace resource_test;

TEST_CASE("fragmented DMA refuses camera above the free memory floor") {
    LeaseOwner owner(min_cpu_headroom_us);
    auto fragmented = healthy;
    fragmented.dma_largest = 36 * kib - 1;
    auto camera = request(Resource::camera);
    camera.peak.dma_largest_after = 32 * kib;
    const auto denied = owner.try_claim(camera, fragmented, {100});
    CHECK_FALSE(denied.lease);
    CHECK(denied.reason == Denial::dma_block);
    CHECK(owner.rejected() == 1);
    fragmented.dma_largest = 36 * kib;
    CHECK(owner.try_claim(camera, fragmented, {100}).lease);
}

TEST_CASE("admission preserves memory floors and checks radio state") {
    LeaseOwner owner(min_cpu_headroom_us);
    auto capabilities = healthy;
    auto work = request(Resource::ble);
    capabilities.internal_free = 95 * kib - 1;
    capabilities.internal_largest = 40 * kib;
    capabilities.dma_largest = 38 * kib;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::internal_floor);
    capabilities.internal_free = 95 * kib;
    work.peak.internal_bytes = 55 * kib + 1;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::internal_floor);
    work.peak.internal_bytes = 55 * kib;
    work.peak.internal_block = capabilities.internal_largest + 1;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::internal_block);
    work.peak.internal_block = 24 * kib;
    work.peak.dma_largest_after = 32 * kib - 1;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::dma_floor);
    work.peak.dma_largest_after = 32 * kib;
    work.peak.psram_largest_after = 1024 * kib - 1;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::psram_floor);
    work.peak.psram_largest_after = 1024 * kib;
    capabilities.radio = RadioState::busy;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::radio_busy);
    capabilities.radio = RadioState::offline;
    work.resource = Resource::tls_handshake;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::radio_offline);
    capabilities.radio = RadioState::connected;
    CHECK(owner.try_claim(work, capabilities, {100}).lease);
    CHECK(owner.rejected() == 7);
}

TEST_CASE("optional CPU floor uses the provisioned headroom threshold") {
    LeaseOwner owner(min_cpu_headroom_us);
    auto capabilities = healthy;
    capabilities.cpu_headroom_us = min_cpu_headroom_us - 1;
    const auto work = request(Resource::flash);
    const auto denied = owner.try_claim(work, capabilities, {100});
    CHECK_FALSE(denied.lease);
    CHECK(denied.reason == Denial::cpu_headroom);
    CHECK(denied.retry_us == LeaseOwner::retry_interval_us);
    CHECK(owner.rejected() == 1);

    LeaseOwner lower_floor(capabilities.cpu_headroom_us);
    CHECK(lower_floor.try_claim(work, capabilities, {100}).lease);
    ++capabilities.cpu_headroom_us;
    CHECK(owner.try_claim(work, capabilities, {100}).lease);
}

TEST_CASE("invalid lease inputs take precedence over busy radio") {
    LeaseOwner owner(min_cpu_headroom_us);
    auto work = request(Resource::tls_handshake);
    auto capabilities = healthy;
    capabilities.radio = RadioState::busy;
    work.use = LeaseUse::voice;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::invalid);
    owner.set_voice_active(true);
    work.resource = Resource::camera;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::invalid);

    work.use = LeaseUse::optional;
    work.queued_at.us = 101;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::invalid);
    work.queued_at.us = 100;
    capabilities.internal_largest = capabilities.internal_free + 1U;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::invalid);
    capabilities.internal_largest = healthy.internal_largest;
    capabilities.dma_largest = capabilities.internal_largest + 1U;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::invalid);
    capabilities.dma_largest = healthy.dma_largest;

    work.peak.internal_bytes = 100 * kib;
    work.peak.dma_largest_after = 40 * kib + 1;
    auto denied = owner.try_claim(work, capabilities, {100});
    CHECK(denied.reason == Denial::invalid);
    CHECK(denied.retry_us == 0);
    capabilities.radio = RadioState::connected;
    denied = owner.try_claim(work, capabilities, {100});
    CHECK(denied.reason == Denial::invalid);
    CHECK(denied.retry_us == 0);
    work.peak.dma_largest_after = 40 * kib;
    work.peak.psram_largest_after = capabilities.psram_largest + 1U;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::invalid);
}

TEST_CASE("voice bypasses optional floors and preserves mixed floors") {
    LeaseOwner owner(min_cpu_headroom_us);
    owner.set_voice_active(true);
    auto work = request(Resource::tls_handshake);
    work.use = LeaseUse::voice;
    work.peak.psram_largest_after = 0;
    auto capabilities = healthy;
    capabilities.cpu_headroom_us = 0;
    capabilities.internal_free = 90 * kib - 1;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::internal_floor);

    ++capabilities.internal_free;
    work.peak.dma_largest_after = 32 * kib - 1;
    CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::dma_floor);
    ++work.peak.dma_largest_after;
    CHECK(owner.try_claim(work, capabilities, {100}).lease);
}

TEST_CASE("BLE and camera charge their trial internal minimums") {
    constexpr std::array resources{Resource::ble, Resource::camera};
    constexpr std::array minimum_bytes{45 * kib, 30 * kib};
    for (std::size_t index = 0; index < resources.size(); ++index) {
        LeaseOwner owner(min_cpu_headroom_us);
        auto work = request(resources[index]);
        work.peak = {1, 1, 1, 32 * kib, 1024 * kib};
        auto capabilities = healthy;
        capabilities.radio = RadioState::offline;
        capabilities.internal_free = 40 * kib + minimum_bytes[index] - 1;
        capabilities.internal_largest = 68 * kib;
        CHECK(owner.try_claim(work, capabilities, {100}).reason == Denial::internal_floor);
        ++capabilities.internal_free;
        CHECK(owner.try_claim(work, capabilities, {100}).lease);
    }
}

TEST_CASE("timeout holds the lease through the last callback") {
    LeaseOwner owner(min_cpu_headroom_us);
    const auto old = owner.try_claim(request(Resource::camera), healthy, {100}).lease;
    REQUIRE(old);
    REQUIRE(owner.reserve_callback(old));
    REQUIRE(owner.reserve_callback(old));
    REQUIRE(owner.stop(old));
    CHECK_FALSE(owner.reserve_callback(old));
    CHECK_FALSE(owner.release(old));
    CHECK(owner.try_claim(request(Resource::flash), healthy, {100}).reason == Denial::busy);
    REQUIRE(owner.callback_drained(old));
    CHECK_FALSE(owner.release(old));
    REQUIRE(owner.callback_drained(old));
    CHECK_FALSE(owner.callback_drained(old));
    REQUIRE(owner.release(old));
    const auto replacement = owner.try_claim(request(Resource::flash), healthy, {100}).lease;
    REQUIRE(replacement);
    CHECK_FALSE(owner.stop(old));
    CHECK_FALSE(owner.release(old));
    REQUIRE(owner.stop(replacement));
    REQUIRE(owner.release(replacement));
}

TEST_CASE("callback capacity holds the lease generation intact") {
    LeaseOwner owner(min_cpu_headroom_us);
    const auto lease = owner.try_claim(request(Resource::camera), healthy, {100}).lease;
    REQUIRE(lease);
    for (unsigned index = 0; index < LeaseOwner::max_callbacks; ++index) {
        REQUIRE(owner.reserve_callback(lease));
    }
    CHECK_FALSE(owner.reserve_callback(lease));
    REQUIRE(owner.stop(lease));
    for (unsigned index = 0; index < LeaseOwner::max_callbacks; ++index) {
        REQUIRE(owner.callback_drained(lease));
    }
    REQUIRE(owner.release(lease));
}

TEST_CASE("failed worker allocation returns a stopped lease") {
    LeaseOwner owner(min_cpu_headroom_us);
    const auto failed = owner.try_claim(request(Resource::camera), healthy, {100}).lease;
    REQUIRE(failed);
    REQUIRE(owner.reserve_callback(failed));
    // The injected allocation failure rejects submission, so no callback will arrive.
    REQUIRE(owner.callback_drained(failed));
    CHECK_FALSE(owner.release(failed));
    REQUIRE(owner.stop(failed));
    REQUIRE(owner.release(failed));
    CHECK(owner.try_claim(request(Resource::ble), healthy, {100}).lease);
}

TEST_CASE("retry windows end under persistent contention") {
    LeaseOwner owner(min_cpu_headroom_us);
    owner.set_voice_active(true);
    auto pending = request(Resource::camera);
    auto denial = owner.try_claim(pending, healthy, {100});
    CHECK(denial.reason == Denial::voice_active);
    CHECK(denial.retry_us == LeaseOwner::retry_interval_us);
    denial = owner.try_claim(pending, healthy, {LeaseOwner::max_queue_us + 99});
    CHECK(denial.reason == Denial::voice_active);
    CHECK(denial.retry_us == 1);
    denial = owner.try_claim(pending, healthy, {LeaseOwner::max_queue_us + 100});
    CHECK(denial.reason == Denial::expired);
    CHECK(denial.retry_us == 0);
    owner.set_voice_active(false);
    pending.deadline.at.us = 101;
    CHECK(owner.try_claim(pending, healthy, {101}).reason == Denial::expired);
    CHECK(owner.try_claim(pending, healthy, {100}).lease);
}

TEST_CASE("seeded lease lifecycle matches a reference model") {
    LeaseOwner owner(min_cpu_headroom_us);
    constexpr unsigned seed = 0x006BEEF;
    std::mt19937 random(seed);
    Lease current{};
    Lease stale{};
    bool voice = false;
    bool stopped = false;
    unsigned outstanding = 0;
    std::uint32_t rejected = 0;
    for (unsigned step = 0; step < 5000; ++step) {
        CAPTURE(seed);
        CAPTURE(step);
        const auto action = random() % 6;
        if (action == 0) {
            voice = !voice;
            owner.set_voice_active(voice);
        } else if (action == 1) {
            const auto claim = owner.try_claim(request(Resource::dma), healthy, {100});
            const bool available = !voice && !current;
            REQUIRE(static_cast<bool>(claim.lease) == available);
            if (available) {
                current = claim.lease;
                stopped = false;
            } else {
                ++rejected;
            }
        } else {
            const bool use_current = random() % 2 == 0;
            const auto token = use_current ? current : stale;
            const bool valid = use_current && current;
            if (action == 2) {
                const bool expected = valid && !stopped && outstanding < LeaseOwner::max_callbacks;
                CHECK(owner.reserve_callback(token) == expected);
                outstanding += expected ? 1U : 0U;
            } else if (action == 3) {
                const bool expected = valid && outstanding > 0;
                CHECK(owner.callback_drained(token) == expected);
                outstanding -= expected ? 1U : 0U;
            } else if (action == 4) {
                CHECK(owner.stop(token) == valid);
                stopped = stopped || valid;
            } else {
                const bool expected = valid && stopped && outstanding == 0;
                CHECK(owner.release(token) == expected);
                if (expected) {
                    stale = current;
                    current = {};
                }
            }
        }
        CHECK(owner.voice_active() == voice);
        CHECK(owner.rejected() == rejected);
    }
}
