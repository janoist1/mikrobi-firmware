#include <doctest.h>

#include <limits>
#include <thread>

#include "clocks.hpp"
#include "doubles/scripted_ble.hpp"
#include "storage_faults.hpp"
#include "support.hpp"

using mikrobi::hal::BufferCompletion;
using mikrobi::hal::Completion;
using mikrobi::hal::Status;
using mikrobi::hal::WallTime;
using mikrobi::host::Admission;
using mikrobi::host::BufferPool;
using namespace mikrobi::test;

namespace {
struct Nothing {};
using Queue = mikrobi::host::OperationQueue<BufferCompletion, Nothing>;
} // namespace

TEST_CASE("the first outcome of an operation wins and is delivered once") {
    BufferPool pool(1, 2, 16);
    Admission admission;
    Queue queue(admission, &pool, 2);
    Events<BufferCompletion> events;
    REQUIRE(queue.submit(request(1, 1, 100), events.receiver(), slot(pool, 0, 4), {}, {0}) ==
            Status::ok);
    BufferCompletion done{};
    done.bytes = 4;
    queue.finish(*queue.pending(), Status::ok, {99}, done);
    queue.finish(queue.newest(), Status::io_error, {99});
    queue.expire({100});
    queue.cancel({1}, {100});
    queue.dispatch();
    queue.dispatch();
    REQUIRE(events.count() == 1);
    CHECK(events.status(0) == Status::ok);
    CHECK(events.all[0].result.operation == request(1, 1).operation);
    CHECK(events.all[0].bytes == 4);
}

TEST_CASE("a result observed at the deadline times out without payload") {
    BufferPool pool(1, 1, 16);
    Admission admission;
    Queue queue(admission, &pool, 1);
    Events<BufferCompletion> events;
    REQUIRE(queue.submit(request(1, 1, 100), events.receiver(), slot(pool, 0, 4), {}, {0}) ==
            Status::ok);
    BufferCompletion done{};
    done.bytes = 4;
    queue.finish(*queue.pending(), Status::ok, {100}, done);
    queue.dispatch();
    REQUIRE(events.count() == 1);
    CHECK(events.status(0) == Status::timed_out);
    CHECK(events.all[0].bytes == 0);
}

TEST_CASE("the buffer belongs to the core again inside its callback") {
    struct Probe {
        BufferPool pool{1, 1, 16};
        bool owned = false;
    } probe;
    Admission admission;
    Queue queue(admission, &probe.pool, 1);
    const mikrobi::hal::Receiver<BufferCompletion> receiver{
        &probe, [](void *context, const BufferCompletion &event) noexcept {
            auto &self = *static_cast<Probe *>(context);
            self.owned = !self.pool.loaned(event.buffer);
        }};
    REQUIRE(queue.submit(request(1, 1), receiver, probe.pool.buffer(0), {}, {0}) == Status::ok);
    CHECK(probe.pool.loaned(probe.pool.buffer(0).handle));
    queue.cancel({1}, {0});
    queue.dispatch();
    CHECK(probe.owned);
}

TEST_CASE("one pool slot moves safely between owner threads") {
    constexpr std::uint8_t kTurns = 100;
    BufferPool pool(1, 1, 1);
    const auto work = [&pool] {
        const auto handle = pool.buffer(0).handle;
        for (std::uint8_t turn = 0; turn < kTurns;) {
            if (pool.acquire(handle)) {
                ++*pool.port_data(handle);
                pool.release(handle);
                ++turn;
            }
        }
    };
    std::thread other(work);
    work();
    other.join();
    CHECK(*pool.core_data(pool.buffer(0).handle) == 2 * kTurns);
}

TEST_CASE("rejected submissions keep the buffer and emit nothing") {
    BufferPool pool(1, 3, 16);
    Admission admission;
    Queue queue(admission, &pool, 1);
    Events<BufferCompletion> events;
    const auto submit = [&](mikrobi::hal::Request request, mikrobi::hal::Buffer buffer) {
        return queue.submit(request, events.receiver(), buffer, {}, {10});
    };
    const auto spare = pool.buffer(1);
    CHECK(submit(request(0, 1), spare) == Status::invalid);
    CHECK(submit(request(1, 0), spare) == Status::invalid);
    CHECK(submit(request(1, 1, 10), spare) == Status::timed_out);
    CHECK(submit(request(1, 1), {{1, 3}, 4}) == Status::invalid);
    CHECK(submit(request(1, 1), {{2, 1}, 4}) == Status::invalid);
    CHECK(submit(request(1, 1), {{1, 1}, 17}) == Status::invalid);
    CHECK(submit(request(1, 1), {{1, 1}, 0}) == Status::invalid);
    CHECK(queue.submit(request(1, 1), {}, spare, {}, {10}) == Status::invalid);
    REQUIRE(submit(request(2, 5), pool.buffer(0)) == Status::ok);
    CHECK(submit(request(2, 5), spare) == Status::invalid);
    CHECK(submit(request(1, 9), spare) == Status::stale);
    CHECK(submit(request(2, 6), spare) == Status::busy);
    CHECK_FALSE(pool.loaned(spare.handle));
    admission.retire({2});
    queue.cancel({2}, {10});
    queue.dispatch();
    CHECK(submit(request(2, 7), spare) == Status::stale);
    CHECK(events.count() == 1);
}

TEST_CASE("monotonic clocks never go back and stepped time moves only on request") {
    const mikrobi::host::HostMonotonicClock real;
    auto previous = real.now().us;
    for (int sample = 0; sample < 1'000; ++sample) {
        const auto now = real.now().us;
        REQUIRE(now >= previous);
        previous = now;
    }
    mikrobi::host::SteppedClock stepped;
    CHECK(stepped.now().us == 0);
    stepped.advance(5);
    CHECK(stepped.now().us == 5);
}

TEST_CASE("wall clock jumps and unknown time leave monotonic deadlines alone") {
    mikrobi::host::SteppedClock monotonic;
    mikrobi::host::InjectedWallClock wall(monotonic);
    WallTime utc{42};
    CHECK(wall.read(utc) == Status::clock_unknown);
    CHECK(utc.unix_us == 42);

    const mikrobi::hal::Deadline deadline{{100}};
    wall.set({1'000'000});
    monotonic.advance(60);
    REQUIRE(wall.read(utc) == Status::ok);
    CHECK(utc.unix_us == 1'000'060);
    wall.set({-5}); // Back before the epoch.
    REQUIRE(wall.read(utc) == Status::ok);
    CHECK(utc.unix_us == -5);
    CHECK_FALSE(deadline.expired(monotonic.now()));
    monotonic.advance(40);
    CHECK(deadline.expired(monotonic.now()));
    REQUIRE(wall.read(utc) == Status::ok);
    CHECK(utc.unix_us == 35);
    wall.set_unknown();
    CHECK(wall.read(utc) == Status::clock_unknown);
    CHECK(utc.unix_us == 35);
}

TEST_CASE("clocks at the end of their range neither wrap nor invent a time") {
    constexpr auto latest = std::numeric_limits<std::int64_t>::max();
    mikrobi::host::SteppedClock monotonic;
    mikrobi::host::InjectedWallClock wall(monotonic);
    WallTime utc{42};
    wall.set({latest});
    REQUIRE(wall.read(utc) == Status::ok);
    CHECK(utc.unix_us == latest);
    monotonic.advance(1);
    utc = {42};
    CHECK(wall.read(utc) == Status::clock_unknown);
    CHECK(utc.unix_us == 42);
    wall.set({-5});
    monotonic.advance(std::uint64_t{1} << 63); // Longer than a signed count can carry.
    CHECK(wall.read(utc) == Status::clock_unknown);
    CHECK(utc.unix_us == 42);
    monotonic.advance(std::numeric_limits<std::uint64_t>::max());
    CHECK(monotonic.now().us == std::numeric_limits<std::uint64_t>::max());
}

TEST_CASE("a newer generation may not strand a live stream") {
    const auto strands = [](std::uint64_t generation, std::uint64_t live, std::uint64_t closes) {
        return Admission::strands({{generation}, 1}, live, {closes});
    };
    CHECK(strands(3, 2, 1));
    CHECK(strands(3, 2, 0));
    CHECK_FALSE(strands(3, 2, 2)); // The fence closes it.
    CHECK_FALSE(strands(2, 2, 1)); // The stream's own generation stays usable.
    CHECK_FALSE(strands(3, 0, 0)); // Nothing is live.
}

TEST_CASE("seeded helpers without choices inject nothing") {
    mikrobi::host::OutcomeScript script;
    script.push_seeded(1, 5, 10, {});
    script.push({Status::io_error, 3});
    CHECK(script.next().status == Status::io_error); // The first entry.
    CHECK_FALSE(mikrobi::host::BleLoss::seeded(1, 0));
    CHECK(mikrobi::host::BleLoss::seeded(1, 1)->exchange == 0);
    CHECK_FALSE(mikrobi::host::seeded_storage_fault(1, 0));
    CHECK(mikrobi::host::seeded_storage_fault(1, 1)(mikrobi::host::StorageStep::publish) !=
          mikrobi::host::StepFault::none);
}
