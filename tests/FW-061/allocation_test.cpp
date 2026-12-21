#include <doctest.h>

#include <atomic>
#include <cstdlib>
#include <new>

#include "clocks.hpp"
#include "doubles/scripted_ble.hpp"
#include "doubles/scripted_buttons.hpp"
#include "support.hpp"

namespace {
std::atomic<std::size_t> allocations{0};
}

// Replaces the global operators of this test program to count allocations.
void *operator new(std::size_t size) {
    ++allocations;
    auto *memory = std::malloc(size > 0 ? size : 1);
    if (memory == nullptr) {
        std::abort();
    }
    return memory;
}
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }

using mikrobi::hal::Status;
using namespace mikrobi::test;

TEST_CASE("polling the scripted BLE peer and buttons allocates nothing") {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool(1, 2, 512);
    const mikrobi::hal::BleCharacteristic data{{1}, {2}};
    mikrobi::host::ScriptedBle ble(pool, clock, {});
    mikrobi::host::ScriptedButtons buttons(clock);
    Events<mikrobi::hal::Completion> controls;
    Events<mikrobi::hal::BufferCompletion> transfers;
    Events<mikrobi::hal::BleScanResult> scans;
    Events<mikrobi::hal::ButtonEvent> edges;
    controls.all.reserve(8);
    transfers.all.reserve(8);
    scans.all.reserve(8);
    edges.all.reserve(8);
    REQUIRE(ble.set_value(data, {1}));
    REQUIRE(ble.advertise({1, 2, 3}));
    const auto quiet_poll = [&] {
        const auto before = allocations.load();
        ble.poll();
        buttons.poll();
        CHECK(allocations.load() == before);
    };
    REQUIRE(ble.scan(request(1, 1), scans.receiver()) == Status::ok);
    REQUIRE(ble.connect(request(1, 2), {}, controls.receiver()) == Status::ok);
    quiet_poll();
    REQUIRE(ble.set_notifications(request(1, 3), data, true, controls.receiver()) == Status::ok);
    REQUIRE(ble.write(request(1, 4), data, slot(pool, 0, 244), transfers.receiver()) == Status::ok);
    REQUIRE(ble.next_notification(request(1, 5), data, pool.buffer(1), transfers.receiver()) ==
            Status::invalid); // Not subscribed until the next poll.
    quiet_poll();
    REQUIRE(ble.notify(data, mikrobi::host::ScriptedBle::Bytes(200, 1)));
    REQUIRE(ble.next_notification(request(1, 5), data, pool.buffer(1), transfers.receiver()) ==
            Status::ok);
    quiet_poll();
    CHECK(transfers.count() == 2);

    REQUIRE(buttons.next(request(1, 1, 5), edges.receiver()) == Status::ok);
    for (std::uint64_t at = 10; at < 30; ++at) {
        buttons.schedule(mikrobi::hal::Button::primary, mikrobi::hal::ButtonEdge::pressed, {at});
    }
    clock.advance(40);
    quiet_poll();
    CHECK(edges.status(0) == Status::timed_out);
}
