#include "lease_fixtures.hpp"
#include "mikrobi/resources/block_pool.hpp"

#include <doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <thread>

using namespace resource_test;

TEST_CASE("voice progresses while each optional lease holder is paused") {
    constexpr std::array resources{Resource::dma, Resource::ble, Resource::camera,
                                   Resource::tls_handshake, Resource::flash};
    for (const auto resource : resources) {
        CAPTURE(resource);
        LeaseOwner owner(min_cpu_headroom_us);
        PcmPool<16, 1> voice;
        decltype(voice)::Storage storage{};
        REQUIRE(voice.initialize(&storage));
        std::atomic<bool> ready{false};
        std::atomic<bool> resume{false};
        bool worker_ok = false;
        std::thread worker([&] {
            const auto lease = owner.try_claim(request(resource), healthy, {100}).lease;
            const bool reserved = lease && owner.reserve_callback(lease);
            ready.store(true);
            while (!resume.load()) {
                std::this_thread::yield();
            }
            worker_ok = reserved && owner.voice_active() && owner.stop(lease) &&
                        owner.callback_drained(lease) && owner.release(lease);
        });
        while (!ready.load()) {
            std::this_thread::yield();
        }
        owner.set_voice_active(true);
        const auto pcm = voice.try_claim(BlockUse::media);
        const bool voice_progress = pcm && voice.release(pcm);
        auto cold = request(Resource::tls_handshake);
        cold.use = LeaseUse::voice;
        const auto blocked_cold_start = owner.try_claim(cold, healthy, {100}).reason;
        resume.store(true);
        worker.join();
        CHECK(voice_progress);
        CHECK(worker_ok);
        CHECK(blocked_cold_start == Denial::busy);
        CHECK(owner.try_claim(request(resource), healthy, {100}).reason == Denial::voice_active);
        const auto voice_tls = owner.try_claim(cold, healthy, {100}).lease;
        REQUIRE(voice_tls);
        REQUIRE(owner.stop(voice_tls));
        REQUIRE(owner.release(voice_tls));
        owner.set_voice_active(false);
        CHECK(owner.try_claim(request(resource), healthy, {100}).lease);
    }
}

TEST_CASE("racing claims grant one lease and one block") {
    constexpr std::array resources{Resource::dma, Resource::ble, Resource::camera,
                                   Resource::tls_handshake, Resource::flash};
    LeaseOwner owner(min_cpu_headroom_us);
    PacketPool<8, 1, 0> pool;
    decltype(pool)::Storage storage{};
    REQUIRE(pool.initialize(&storage));
    std::array<Lease, resources.size()> leases{};
    std::array<BlockHandle, resources.size()> blocks{};
    std::array<std::thread, resources.size()> workers;
    std::atomic<unsigned> ready{0};
    std::atomic<bool> start{false};
    for (std::size_t index = 0; index < workers.size(); ++index) {
        workers[index] = std::thread([&, index] {
            ++ready;
            while (!start.load()) {
                std::this_thread::yield();
            }
            leases[index] = owner.try_claim(request(resources[index]), healthy, {100}).lease;
            blocks[index] = pool.try_claim(BlockUse::media);
        });
    }
    while (ready.load() < workers.size()) {
        std::this_thread::yield();
    }
    start.store(true);
    for (auto &worker : workers) {
        worker.join();
    }
    const auto claimed = [](auto token) { return static_cast<bool>(token); };
    REQUIRE(std::count_if(leases.begin(), leases.end(), claimed) == 1);
    REQUIRE(std::count_if(blocks.begin(), blocks.end(), claimed) == 1);
    CHECK(owner.rejected() == resources.size() - 1);
    for (std::size_t index = 0; index < workers.size(); ++index) {
        if (leases[index]) {
            REQUIRE(owner.stop(leases[index]));
            REQUIRE(owner.release(leases[index]));
        }
        if (blocks[index]) {
            REQUIRE(pool.release(blocks[index]));
        }
    }
    CHECK(pool.counts().free == 1);
}

namespace {

template <typename Attempt> unsigned race_lifecycle(Attempt attempt) {
    std::array<std::thread, 4> workers;
    std::atomic<unsigned> ready{0};
    std::atomic<unsigned> succeeded{0};
    for (auto &worker : workers) {
        worker = std::thread([&] {
            ++ready;
            while (ready.load() < workers.size()) {
                std::this_thread::yield();
            }
            if (attempt()) {
                ++succeeded;
            }
        });
    }
    for (auto &worker : workers) {
        worker.join();
    }
    return succeeded.load();
}

} // namespace

TEST_CASE("racing lifecycle calls preserve callback bounds and lease ownership") {
    LeaseOwner owner(min_cpu_headroom_us);
    for (unsigned round = 0; round < 32; ++round) {
        CAPTURE(round);
        const auto lease = owner.try_claim(request(Resource::camera), healthy, {100}).lease;
        REQUIRE(lease);
        for (unsigned pending = 0; pending < LeaseOwner::max_callbacks - 1; ++pending) {
            REQUIRE(owner.reserve_callback(lease));
        }
        REQUIRE(race_lifecycle([&] { return owner.reserve_callback(lease); }) == 1);
        for (unsigned pending = 0; pending < LeaseOwner::max_callbacks - 1; ++pending) {
            REQUIRE(owner.callback_drained(lease));
        }
        REQUIRE(owner.stop(lease));
        REQUIRE(race_lifecycle([&] { return owner.callback_drained(lease); }) == 1);
        REQUIRE(race_lifecycle([&] { return owner.release(lease); }) == 1);
    }
}
