#include <doctest.h>

#include <atomic>
#include <memory>
#include <optional>
#include <thread>

#include "allocation.hpp"
#include "fake_engine.hpp"
#include "mikrobi/wake/detector.hpp"
#include "mikrobi/wake/queue.hpp"

namespace {
using namespace mikrobi;
using test::FakeEngine;

struct Clock final : hal::MonotonicClock {
    mutable std::uint64_t us = 0;
    std::uint64_t step = 0; // Per look.
    hal::MonotonicTime now() const noexcept override { return {us += step}; }
};

wake::Block block(std::int16_t value) {
    wake::Block pcm{};
    pcm.fill(value);
    return pcm;
}

struct Bench {
    static constexpr wake::Rules rules{{{0.8F, 3}, {0.5F, 2}}};
    FakeEngine engine;
    Clock clock;
    wake::Detector detector{engine, rules, 1, clock};
    std::uint64_t at = 0;

    std::optional<wake::Hit> hear(std::int16_t value) {
        const auto hit = detector.hear(at, block(value));
        at += 160;
        return hit;
    }
    // One step of the models is three blocks.
    std::optional<wake::Hit> step(std::int16_t value) {
        std::optional<wake::Hit> hit;
        for (int i = 0; i < 3; ++i) {
            const auto now = hear(value);
            hit = now ? now : hit;
        }
        return hit;
    }
};
} // namespace

TEST_CASE("a full window above the cutoff is one hit of its model") {
    Bench bench;
    CHECK_FALSE(bench.step(900));
    CHECK_FALSE(bench.step(900)); // The window of three is not full, whatever the mean is.
    const auto hit = bench.step(900);
    REQUIRE(hit);
    CHECK(hit->model == 0);
    CHECK(hit->score == doctest::Approx(0.9));
    CHECK(hit->end == 9 * 160);
}

TEST_CASE("each model has its own window and cutoff") {
    Bench bench;
    CHECK_FALSE(bench.step(-600));
    const auto hit = bench.step(-600);
    REQUIRE(hit);
    CHECK(hit->model == 1);
}

TEST_CASE("a mean at the cutoff is no hit") {
    FakeEngine engine;
    const Clock clock;
    wake::Detector detector{engine, {{{0.5F, 1}, {0.5F, 1}}}, 1, clock};
    for (std::uint64_t at = 0; at < 9 * 160; at += 160) {
        CHECK_FALSE(detector.hear(at, block(500)));
    }
    CHECK(detector.take_stats(0).peak == 0.5F);
}

TEST_CASE("one low step lowers the mean until it leaves the window") {
    Bench bench;
    bench.step(1000);
    bench.step(100);
    CHECK_FALSE(bench.step(1000)); // 0.7
    CHECK_FALSE(bench.step(1000)); // 0.7
    CHECK(bench.step(1000));
}

TEST_CASE("nothing from before a gap counts") {
    Bench bench;
    bench.step(900);
    bench.step(900);
    const auto resets = bench.engine.resets;
    bench.at += 160;
    CHECK_FALSE(bench.step(900));
    CHECK(bench.engine.resets == resets + 1);
    CHECK(bench.detector.restarts() == 1);
    CHECK_FALSE(bench.step(900));
    CHECK(bench.step(900));
}

TEST_CASE("a hit is followed by a deaf second and a fresh start") {
    Bench bench;
    bench.step(900);
    bench.step(900);
    REQUIRE(bench.step(900));
    const auto heard = bench.engine.blocks;
    for (int i = 0; i < 100; ++i) {
        CHECK_FALSE(bench.hear(900));
    }
    CHECK(bench.engine.blocks == heard); // Not even computed.
    CHECK_FALSE(bench.step(900));
    CHECK_FALSE(bench.step(900));
    CHECK(bench.step(900));
}

TEST_CASE("a failed model gives no hit and loses its window") {
    Bench bench;
    bench.step(900);
    bench.step(900);
    bench.engine.broken = true;
    CHECK_FALSE(bench.step(900));
    bench.engine.broken = false;
    CHECK_FALSE(bench.step(900));
    CHECK_FALSE(bench.step(900));
    CHECK(bench.step(900));
    CHECK(bench.detector.take_stats(0).failures == 1);
}

TEST_CASE("the gain saturates and only the engine gets it") {
    FakeEngine engine;
    const Clock clock;
    wake::Detector detector{engine, {}, 3, clock};
    detector.hear(0, block(20'000));
    CHECK(engine.last == block(32'767));
    detector.hear(160, block(-20'000));
    CHECK(engine.last == block(-32'768));
    detector.hear(320, block(-5));
    CHECK(engine.last == block(-15));
}

TEST_CASE("the numbers of each model start anew after a look") {
    Bench bench;
    bench.clock.step = 7;
    bench.step(300);
    bench.step(300);
    bench.step(300);
    const auto stats = bench.detector.take_stats(0);
    CHECK(stats.runs == 3);
    CHECK(stats.total_us == 21);
    CHECK(stats.max_us == 7);
    CHECK(stats.peak == doctest::Approx(0.3));
    CHECK(bench.detector.take_stats(0).runs == 0);
    CHECK(bench.detector.take_stats(0).peak == 0);
}

TEST_CASE("an engine with one model never asks for the second") {
    FakeEngine engine(1);
    const Clock clock;
    wake::Detector detector{engine, {{{0.5F, 1}, {0.0F, 1}}}, 1, clock};
    for (std::uint64_t at = 0; at < 6 * 160; at += 160) {
        CHECK_FALSE(detector.hear(at, block(-900)));
    }
    CHECK(detector.take_stats(1).runs == 0);
}

TEST_CASE("a full queue drops the newest block and the detector sees the gap") {
    const auto store = std::make_unique<wake::Queue::Store>();
    wake::Queue queue(*store);
    CHECK(queue.front() == nullptr);
    std::uint64_t at = 0;
    for (; at < 18 * 160; at += 160) {
        queue.push(at, block(1));
    }
    CHECK(queue.dropped() == 2);

    FakeEngine engine;
    const Clock clock;
    wake::Detector detector{engine, {}, 1, clock};
    const auto drain = [&] {
        unsigned taken = 0;
        for (; const auto *heard = queue.front(); queue.pop(), ++taken) {
            detector.hear(heard->first, heard->pcm);
        }
        return taken;
    };
    CHECK(drain() == 16);
    CHECK(detector.restarts() == 0);
    queue.push(at, block(1));
    CHECK(drain() == 1);
    CHECK(detector.restarts() == 1);
}

TEST_CASE("two tasks share the queue without a torn block") {
    const auto store = std::make_unique<wake::Queue::Store>();
    wake::Queue queue(*store);
    constexpr int count = 20'000;
    std::atomic<bool> done{false};
    std::thread producer([&queue, &done] {
        for (int i = 0; i < count; ++i) {
            queue.push(static_cast<std::uint64_t>(i) * 160, block(static_cast<std::int16_t>(i)));
        }
        done = true;
    });
    int taken = 0;
    bool whole = true;
    for (bool last = false; !last;) {
        last = done;
        for (; const auto *heard = queue.front(); queue.pop(), ++taken) {
            whole = whole && heard->pcm == block(static_cast<std::int16_t>(heard->first / 160));
        }
    }
    producer.join();
    CHECK(whole);
    CHECK(taken + static_cast<int>(queue.dropped()) == count);
}

TEST_CASE("the detector allocates nothing after its start") {
    Bench bench;
    const auto store = std::make_unique<wake::Queue::Store>();
    wake::Queue queue(*store);
    const auto before = test::allocation_count();
    for (int i = 0; i < 300; ++i) {
        queue.push(bench.at, block(900));
        bench.hear(900);
        queue.pop();
    }
    CHECK(test::allocation_count() == before);
}

TEST_CASE("a new gain starts afresh, a new cutoff counts at once and the same gain does nothing") {
    Bench bench;
    bench.step(300);
    bench.step(300);
    const auto resets = bench.engine.resets;
    bench.detector.set_gain(1);
    CHECK(bench.engine.resets == resets);
    bench.detector.set_cutoff(0, 0.25F);
    CHECK(bench.step(300)); // The two steps from before still count.
    bench.at += wake::Detector::refractory;
    bench.step(300);
    bench.step(300);
    bench.detector.set_gain(2);
    CHECK_FALSE(bench.step(300));
    CHECK_FALSE(bench.step(300));
    const auto hit = bench.step(300);
    REQUIRE(hit);
    CHECK(hit->score == doctest::Approx(0.6));
}
