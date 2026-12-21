#include <doctest.h>

#include <cstring>
#include <limits>
#include <type_traits>

#include "fakes/audio.hpp"
#include "mikrobi/hal/ble_central.hpp"
#include "mikrobi/hal/buttons.hpp"
#include "mikrobi/hal/camera.hpp"
#include "mikrobi/hal/display.hpp"
#include "mikrobi/hal/network.hpp"
#include "mikrobi/hal/power.hpp"
#include "mikrobi/hal/storage.hpp"
#include "mikrobi/hal/wake_inference.hpp"
#include "mikrobi/hal/wall_clock.hpp"

namespace mikrobi::test {
struct PoolTestAccess {
    static bool acquire(Pool &pool) noexcept { return pool.acquire(0); }
    static void release(Pool &pool) noexcept { pool.release(0); }
};
} // namespace mikrobi::test

namespace {
using namespace mikrobi;
using namespace mikrobi::hal;
using namespace mikrobi::test;

static_assert(!std::is_convertible_v<SampleDuration, SamplePosition>);
static_assert(!std::is_convertible_v<SampleRate, SampleDuration>);

struct Report {
    std::array<contract::Violation, 4> violations{};
    std::size_t count = 0;
};

Report *current_report = nullptr;

void record(const contract::Violation &violation) noexcept {
    auto &report = *current_report;
    if (report.count < report.violations.size()) {
        report.violations[report.count] = violation;
    }
    ++report.count;
}

class RecordContracts {
  public:
    RecordContracts() noexcept : previous_(contract::set_handler(record)) {
        current_report = &report;
    }
    ~RecordContracts() {
        contract::set_handler(previous_);
        current_report = nullptr;
    }
    RecordContracts(const RecordContracts &) = delete;
    RecordContracts &operator=(const RecordContracts &) = delete;

    Report report{};

  private:
    contract::Handler previous_;
};

} // namespace

TEST_CASE("contract operands and handlers follow the build mode") {
    RecordContracts recorded;
    int count = 0;
    MIKROBI_REQUIRE(++count == 0);
    MIKROBI_ENSURE(++count == 0);
    const int invariant_line = __LINE__ + 1;
    MIKROBI_INVARIANT(++count == 0);
#if defined(NDEBUG) && !defined(MIKROBI_SANITIZED)
    CHECK(count == 0);
    CHECK(recorded.report.count == 0);
#else
    CHECK(count == 3);
    REQUIRE(recorded.report.count == 3);
    CHECK(recorded.report.violations[0].kind == contract::Kind::precondition);
    CHECK(recorded.report.violations[1].kind == contract::Kind::postcondition);
    const auto &last = recorded.report.violations[2];
    CHECK(last.kind == contract::Kind::invariant);
    CHECK(last.line == invariant_line);
    CHECK(std::strcmp(last.file, __FILE__) == 0);
    CHECK(std::strcmp(last.expression, "++count == 0") == 0);
#endif
    static_cast<void>(invariant_line);
}

TEST_CASE("sample clocks preserve units and reject wrap or overflow") {
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    SamplePosition end{0};
    REQUIRE(advance({max - 1}, {1}, end));
    CHECK(end.value == max);
    CHECK_FALSE(advance(end, {1}, end));
    CHECK(end.value == max);
    SampleDuration count{};
    REQUIRE(distance({max - 42}, end, count));
    CHECK(count.value == 42);
    CHECK_FALSE(distance(end, {0}, count));
    CHECK(count.value == 42);
    REQUIRE(counter_delta(0xfffffff0U, 0x10U, count));
    CHECK(count.value == 32);
    REQUIRE(counter_delta(0, 0x7fffffffU, count));
    CHECK(count.value == 0x7fffffffU);
    CHECK_FALSE(counter_delta(0, 0x80000000U, count));
    CHECK_FALSE(counter_delta(5, 4, count));
    CHECK(count.value == 0x7fffffffU);
    std::uint64_t us = 0;
    REQUIRE(duration_us({1}, {16'000}, us));
    CHECK(us == 62);
    REQUIRE(duration_us({max}, {1'000'000}, us));
    CHECK(us == max);
    CHECK_FALSE(duration_us({max}, {999'999}, us));
    CHECK_FALSE(duration_us({1}, {0}, us));
    CHECK_FALSE(duration_us({max / 1'000'000 + 1}, {1}, us));
    CHECK(us == max);
}

TEST_CASE("zero-capacity audio queue rejects loans") {
    SteppedClock clock;
    Pool pool;
    AudioQueue<CapturedAudio, 0> queue{pool, clock};
    Events<CapturedAudio> events;
    CHECK(queue.submit(make_request(1, 1, 10), pool.buffer(0), events.receiver(), {}) ==
          Status::busy);
    queue.poll();
    CHECK(events.count == 0);
    CHECK(pool.owned_by_core(0));
}

TEST_CASE("timed out buffers return exactly once") {
    AudioFixture fixture;
    const auto first = make_request(1, 1, 10);
    REQUIRE(fixture.submit(first, 0) == Status::ok);
    REQUIRE(fixture.submit(make_request(1, 2, 10), 1) == Status::ok);
    CHECK(fixture.submit(make_request(1, 3, 10), 2) == Status::busy);
    CHECK(fixture.pool.owned_by_core(2));
    fixture.clock.set(9);
    fixture.capture.poll();
    CHECK(fixture.events.count == 0);
    CHECK_FALSE(fixture.pool.owned_by_core(0));
    fixture.clock.set(10);
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 2);
    CHECK(fixture.events.values[0].transfer.result.status == Status::timed_out);
    CHECK(fixture.events.values[0].transfer.bytes == 0);
    CHECK(fixture.events.values[0].transfer.result.operation == first.operation);
    CHECK(fixture.pool.owned_by_core(0));
    CHECK(fixture.pool.owned_by_core(1));
    CHECK(fixture.submit(make_request(1, 4, 10), 0) == Status::timed_out);
    CHECK(fixture.pool.owned_by_core(0));
    fixture.capture.late_completion(first.operation);
    fixture.capture.cancel({1});
    fixture.capture.poll();
    CHECK(fixture.events.count == 2);
}

TEST_CASE("late callbacks after cancel leave a reused slot alone") {
    AudioFixture fixture;
    const auto old = make_request(1, 1, 100);
    const auto next = make_request(2, 1, 100);
    REQUIRE(fixture.submit(old, 0) == Status::ok);
    fixture.capture.cancel({1});
    fixture.capture.cancel({1});
    CHECK(fixture.events.count == 0);
    CHECK_FALSE(fixture.pool.owned_by_core(0));
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 1);
    CHECK(fixture.events.values[0].transfer.result.status == Status::cancelled);
    CHECK(fixture.events.values[0].transfer.result.operation == old.operation);
    REQUIRE(fixture.submit(next, 0) == Status::ok);
    fixture.capture.late_completion(old.operation);
    fixture.capture.cancel({1});
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 1);
    CHECK_FALSE(fixture.pool.owned_by_core(0));
    fixture.capture.complete(next.operation, {80});
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 2);
    CHECK(fixture.events.values[1].transfer.result.operation == next.operation);
    CHECK(fixture.events.values[1].transfer.result.status == Status::ok);
    CHECK(fixture.events.values[1].first.value == 80);
    CHECK(fixture.pool.owned_by_core(0));
}

TEST_CASE("strict fakes flag duplicate completion and use after return") {
    RecordContracts recorded;
    AudioFixture fixture;
    const auto pending = make_request(1, 1, 10);
    REQUIRE(fixture.submit(pending, 0) == Status::ok);
    fixture.capture.complete(pending.operation, {0});
    fixture.capture.complete(pending.operation, {0});
    fixture.capture.cancel({1});
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 1);
    CHECK(fixture.events.values[0].transfer.result.status == Status::ok);
    CHECK_FALSE(fixture.capture.write_sample(pending.operation, 0, 7));
#if defined(NDEBUG) && !defined(MIKROBI_SANITIZED)
    CHECK(recorded.report.count == 0);
#else
    REQUIRE(recorded.report.count == 2);
    for (std::size_t i = 0; i < recorded.report.count; ++i) {
        CHECK(recorded.report.violations[i].kind == contract::Kind::precondition);
    }
#endif
    CHECK(fixture.pool.owned_by_core(0));
}

TEST_CASE("hardware callback ingress delivers a matching capture operation") {
    AudioFixture fixture;
    const auto request = make_request(1, 1, 10);
    REQUIRE(fixture.submit(request, 0) == Status::ok);
    fixture.capture.late_completion(request.operation);
    fixture.capture.poll();
    const auto count = fixture.events.count;
    // Drain on a regression so the doctest assertion reports the missing delivery.
    fixture.capture.cancel({1});
    fixture.capture.poll();
    REQUIRE(count == 1);
    CHECK(fixture.events.values[0].transfer.result.operation == request.operation);
    CHECK(fixture.events.values[0].transfer.result.status == Status::ok);
    CHECK(fixture.pool.owned_by_core(0));
}

TEST_CASE("retired and superseded submissions return stale without a contract") {
    RecordContracts recorded;
    AudioFixture fixture;
    fixture.capture.cancel({1});
    CHECK(fixture.submit(make_request(1, 1, 10), 0) == Status::stale);
    REQUIRE(fixture.submit(make_request(3, 1, 10), 1) == Status::ok);
    CHECK(fixture.submit(make_request(2, 1, 10), 0) == Status::stale);
    CHECK(fixture.pool.owned_by_core(0));
    CHECK(recorded.report.count == 0);
    fixture.capture.cancel({3});
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 1);
    CHECK(fixture.events.values[0].transfer.result.status == Status::cancelled);
}

TEST_CASE("capture callbacks keep submission order after queue slot reuse") {
    AudioFixture fixture;
    const auto first = make_request(1, 1, 100);
    const auto second = make_request(1, 2, 100);
    const auto third = make_request(1, 3, 100);
    REQUIRE(fixture.submit(first, 0) == Status::ok);
    REQUIRE(fixture.submit(second, 1) == Status::ok);
    fixture.capture.complete(first.operation, {0});
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 1);
    REQUIRE(fixture.submit(third, 0) == Status::ok);
    fixture.capture.complete(third.operation, {2 * Pool::frames});
    fixture.capture.poll();
    CHECK(fixture.events.count == 1);
    CHECK_FALSE(fixture.pool.owned_by_core(0));
    fixture.capture.cancel({1});
    fixture.capture.poll();
    REQUIRE(fixture.events.count == 3);
    CHECK(fixture.events.values[1].transfer.result.operation == second.operation);
    CHECK(fixture.events.values[1].transfer.result.status == Status::cancelled);
    CHECK(fixture.events.values[2].transfer.result.operation == third.operation);
    CHECK(fixture.events.values[2].transfer.result.status == Status::ok);
}

TEST_CASE("double releasing a fake loan violates the release precondition") {
    RecordContracts recorded;
    Pool pool;
    REQUIRE(PoolTestAccess::acquire(pool));
    PoolTestAccess::release(pool);
    CHECK(recorded.report.count == 0);
    PoolTestAccess::release(pool);
#if defined(NDEBUG) && !defined(MIKROBI_SANITIZED)
    CHECK(recorded.report.count == 0);
#else
    REQUIRE(recorded.report.count == 1);
    CHECK(recorded.report.violations[0].kind == contract::Kind::precondition);
#endif
    CHECK(pool.owned_by_core(0));
}

namespace {
class EchoBlock {
  public:
    EchoBlock(AudioPlayback &speaker, Pool &pool) noexcept : speaker_(speaker), pool_(pool) {}

    void accept(const CapturedAudio &event) noexcept {
        if (event.transfer.result.operation.generation.value != generation.value ||
            event.transfer.result.status != Status::ok) {
            return;
        }
        const auto slot = event.transfer.buffer.slot;
        for (std::size_t i = 0; i < event.frames.value; ++i) {
            const auto sample = pool_.read_core(slot, i);
            pool_.write_core(slot, i, static_cast<std::int16_t>(sample / 2));
        }
        play_status = speaker_.play(
            {{generation, event.transfer.result.operation.sequence}, {{100}}},
            {{event.transfer.buffer, event.transfer.bytes}, event.first, event.frames, {16'000}},
            played.receiver());
    }

    Generation generation{1};
    Status play_status = Status::unavailable;
    Events<PlayedAudio> played;

  private:
    AudioPlayback &speaker_;
    Pool &pool_;
};

void echo(void *context, const CapturedAudio &event) noexcept {
    static_cast<EchoBlock *>(context)->accept(event);
}

} // namespace

TEST_CASE("portable core moves capture through processing to playback and cancels") {
    RecordContracts recorded;
    AudioFixture fixture;
    PlaybackFake output{fixture.pool, fixture.clock};
    EchoBlock consumer{output, fixture.pool};
    AudioCapture &mic = fixture.capture;
    const Receiver<CapturedAudio> receiver{&consumer, echo};
    const auto first = make_request(1, 1, 100);
    REQUIRE(mic.capture(first, fixture.pool.buffer(0), {16'000}, receiver) == Status::ok);
    REQUIRE(fixture.capture.write_sample(first.operation, 0, 900));
    fixture.capture.complete(first.operation, {0});
    mic.poll();
    REQUIRE(consumer.play_status == Status::ok);
    const auto sample = output.read_sample(first.operation, 0);
    REQUIRE(sample.has_value());
    CHECK(sample.value() == 450);
    output.complete(first.operation);
    output.poll();
    REQUIRE(consumer.played.count == 1);
    CHECK(consumer.played.values[0].rendered.value == Pool::frames);
    CHECK(fixture.pool.owned_by_core(0));

    const auto second = make_request(1, 2, 100);
    REQUIRE(mic.capture(second, fixture.pool.buffer(1), {16'000}, receiver) == Status::ok);
    fixture.capture.complete(second.operation, {Pool::frames});
    mic.poll();
    REQUIRE_FALSE(fixture.pool.owned_by_core(1));
    const auto third = make_request(1, 3, 100);
    REQUIRE(mic.capture(third, fixture.pool.buffer(2), {16'000}, receiver) == Status::ok);
    fixture.capture.complete(third.operation, {2 * Pool::frames});
    consumer.play_status = Status::unavailable;
    consumer.generation = {2};
    mic.cancel({1});
    output.cancel({1});
    mic.poll();
    output.poll();
    REQUIRE(consumer.played.count == 2);
    CHECK(consumer.played.values[1].transfer.result.operation == second.operation);
    CHECK(consumer.played.values[1].transfer.result.status == Status::cancelled);
    CHECK(consumer.played.values[1].rendered.value == 0);
    CHECK(fixture.pool.owned_by_core(1));
    CHECK(fixture.pool.owned_by_core(2));
    CHECK(consumer.play_status == Status::unavailable);
    CHECK(recorded.report.count == 0);
}
