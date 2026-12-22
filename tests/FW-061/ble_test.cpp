#include <doctest.h>

#include "clocks.hpp"
#include "doubles/scripted_ble.hpp"
#include "support.hpp"

using mikrobi::hal::BleCharacteristic;
using mikrobi::hal::Status;
using mikrobi::host::BleLoss;
using mikrobi::host::ScriptedBle;
using namespace mikrobi::test;

namespace {

const mikrobi::hal::BlePeer kPeer{{1, 2, 3, 4, 5, 6}, true};
const BleCharacteristic kData{{1}, {2}};
const BleCharacteristic kUnknown{{1}, {3}};

struct Central {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool{1, 3, 1024};
    ScriptedBle ble{pool, clock, kPeer};
    Events<mikrobi::hal::BleScanResult> scans;
    Events<mikrobi::hal::Completion> controls;
    Events<mikrobi::hal::BufferCompletion> transfers;
    std::uint64_t sequence = 0;

    Central() { REQUIRE(ble.set_value(kData, {'o', 'l', 'd'})); }

    mikrobi::hal::Request next(std::uint64_t generation) { return request(generation, ++sequence); }
    Status connect(std::uint64_t generation) {
        REQUIRE(ble.connect(next(generation), kPeer, controls.receiver()) == Status::ok);
        ble.poll();
        return controls.status(controls.count() - 1);
    }
    Status write(std::uint64_t generation, const std::string &value) {
        const auto buffer = slot(pool, 0, value.size());
        fill(pool, buffer, value);
        const auto status = ble.write(next(generation), kData, buffer, transfers.receiver());
        if (status != Status::ok) {
            return status;
        }
        ble.poll();
        return transfers.status(transfers.count() - 1);
    }
    void subscribe(std::uint64_t generation, bool enabled = true) {
        const auto before = controls.count();
        REQUIRE(ble.set_notifications(next(generation), kData, enabled, controls.receiver()) ==
                Status::ok);
        ble.poll();
        REQUIRE(controls.status(before) == Status::ok);
    }
    Status wait(std::uint64_t generation, std::uint16_t index) {
        return ble.next_notification(next(generation), kData, pool.buffer(index),
                                     transfers.receiver());
    }
    std::string stored() const {
        const auto bytes = ble.value(kData);
        REQUIRE(bytes);
        return {bytes->begin(), bytes->end()};
    }
};

} // namespace

TEST_CASE("a scripted peer is found, linked, read, written and notifies") {
    Central central;
    auto &ble = central.ble;
    REQUIRE(ble.scan(central.next(1), central.scans.receiver()) == Status::ok);
    ble.poll();
    CHECK(central.scans.count() == 0);
    REQUIRE(ble.advertise({9, 8, 7}));
    ble.poll();
    REQUIRE(central.scans.count() == 1);
    CHECK(central.scans.all[0].bytes == 3);
    CHECK(central.scans.all[0].advertisement[2] == 7);
    CHECK(central.scans.all[0].peer.address == kPeer.address);

    CHECK(central.write(1, "x") == Status::disconnected); // No link yet.
    REQUIRE(central.connect(1) == Status::ok);
    CHECK(central.write(1, "new") == Status::ok);
    CHECK(central.stored() == "new");
    const auto receiver = central.transfers.receiver();
    REQUIRE(ble.read(central.next(1), kUnknown, central.pool.buffer(1), receiver) == Status::ok);
    REQUIRE(ble.read(central.next(1), kData, central.pool.buffer(2), receiver) == Status::ok);
    ble.poll();
    REQUIRE(central.transfers.count() == 3);
    CHECK(central.transfers.status(1) == Status::not_found);
    CHECK(text(central.pool, central.transfers.all[2]) == "new");

    CHECK(ble.next_notification(central.next(1), kData, central.pool.buffer(1), receiver) ==
          Status::invalid);
    CHECK_FALSE(ble.notify(kData, {'l', 'o', 's', 't'})); // Nobody subscribed.
    REQUIRE(ble.set_notifications(central.next(1), kData, true, central.controls.receiver()) ==
            Status::ok);
    ble.poll();
    REQUIRE(ble.next_notification(central.next(1), kData, central.pool.buffer(1), receiver) ==
            Status::ok);
    ble.poll();
    CHECK(central.transfers.count() == 3);
    REQUIRE(ble.notify(kData, {'h', 'i'}));
    ble.poll();
    REQUIRE(central.transfers.count() == 4);
    CHECK(text(central.pool, central.transfers.all[3]) == "hi");
}

TEST_CASE("BLE loss at a checkpoint decides whether the peer kept the write") {
    for (const auto checkpoint :
         {BleLoss::Checkpoint::before_effect, BleLoss::Checkpoint::after_effect}) {
        Central central;
        central.ble.lose_link_at(BleLoss{1, checkpoint});
        REQUIRE(central.connect(1) == Status::ok);
        CHECK(central.write(1, "one") == Status::ok);
        CHECK(central.write(1, "two") == Status::disconnected);
        CHECK(central.transfers.all[1].bytes == 0);
        CHECK(central.write(1, "three") == Status::disconnected); // Rejected, link is gone.
        CHECK(central.transfers.count() == 2);
        CHECK(central.stored() ==
              (checkpoint == BleLoss::Checkpoint::before_effect ? "one" : "two"));
        CHECK(central.ble.connect(central.next(1), kPeer, central.controls.receiver()) ==
              Status::invalid); // A link needs a new generation.
        REQUIRE(central.connect(2) == Status::ok);
        CHECK(central.write(2, "resumed") == Status::ok);
    }
}

TEST_CASE("link loss and disconnect return every BLE buffer before the fence") {
    Central central;
    auto &ble = central.ble;
    REQUIRE(central.connect(1) == Status::ok);
    REQUIRE(ble.set_notifications(central.next(1), kData, true, central.controls.receiver()) ==
            Status::ok);
    ble.poll();
    struct Order {
        ScriptedBle *ble;
        mikrobi::host::BufferPool *pool;
        std::vector<int> seen;
        bool returned = false;
    } order{&ble, &central.pool, {}, false};
    const auto wait = [&](std::uint64_t generation, std::uint16_t index) {
        return ble.next_notification(
            central.next(generation), kData, central.pool.buffer(index),
            {&order, [](void *context, const mikrobi::hal::BufferCompletion &event) noexcept {
                 static_cast<Order *>(context)->seen.push_back(
                     event.result.status == Status::cancelled ? 1 : 2);
             }});
    };
    REQUIRE(wait(1, 0) == Status::ok);
    central.ble.script.push({Status::ok, 1'000}); // Outstanding when the fence arrives.
    REQUIRE(ble.read(central.next(1), kData, central.pool.buffer(1),
                     central.transfers.receiver()) == Status::ok);
    CHECK(ble.disconnect(request(1, 99), {1}, central.controls.receiver()) == Status::invalid);
    REQUIRE(ble.disconnect(request(2, 1), {1},
                           {&order, [](void *context, const mikrobi::hal::Completion &) noexcept {
                                auto &self = *static_cast<Order *>(context);
                                self.seen.push_back(3);
                                self.returned = !self.pool->loaned(self.pool->buffer(0).handle) &&
                                                !self.pool->loaned(self.pool->buffer(1).handle);
                            }}) == Status::ok);
    ble.poll();
    CHECK(order.seen == std::vector<int>{1, 3});
    CHECK(order.returned);
    REQUIRE(central.transfers.count() == 1);
    CHECK(central.transfers.status(0) == Status::cancelled);

    central.sequence = 1;
    REQUIRE(central.connect(2) == Status::ok);
    REQUIRE(ble.set_notifications(central.next(2), kData, true, central.controls.receiver()) ==
            Status::ok);
    ble.poll();
    REQUIRE(wait(2, 0) == Status::ok);
    ble.lose_link();
    ble.poll();
    CHECK(order.seen == std::vector<int>{1, 3, 2});
}

TEST_CASE("seeded BLE loss replays the same transfer") {
    const auto run = [](std::uint32_t seed) {
        Central central;
        central.ble.lose_link_at(BleLoss::seeded(seed, 6));
        std::string trace;
        std::uint64_t generation = 1;
        REQUIRE(central.connect(generation) == Status::ok);
        for (char chunk = 'a'; chunk < 'g'; ++chunk) {
            if (central.write(generation, std::string(1, chunk)) == Status::disconnected) {
                trace += central.stored() == std::string(1, chunk) ? '+' : '-';
                REQUIRE(central.connect(++generation) == Status::ok);
            }
            trace += chunk;
        }
        return trace;
    };
    CHECK(run(3) == run(3));
    CHECK(run(3).size() == 7); // Exactly one loss.
    bool differs = false;
    for (std::uint32_t seed = 4; seed < 12; ++seed) {
        differs = differs || run(seed) != run(3);
    }
    CHECK(differs);
}

TEST_CASE("BLE data larger than the radio allows is refused before it is stored") {
    Central central;
    auto &ble = central.ble;
    using Bytes = ScriptedBle::Bytes;
    CHECK_FALSE(ble.advertise(Bytes(32, 1)));
    REQUIRE(ble.advertise(Bytes(31, 7)));
    CHECK_FALSE(ble.set_value(kUnknown, Bytes(513, 1)));
    CHECK_FALSE(ble.value(kUnknown));
    REQUIRE(ble.set_value(kUnknown, Bytes(512, 9)));
    REQUIRE(ble.scan(central.next(1), central.scans.receiver()) == Status::ok);
    ble.poll();
    CHECK(central.scans.all.at(0).bytes == 31);
    CHECK(central.scans.all[0].advertisement[30] == 7);

    REQUIRE(central.connect(1) == Status::ok);
    REQUIRE(ble.transfer_limit() == 244); // MTU 247 minus the ATT header.
    CHECK(central.write(1, std::string(245, 'x')) == Status::invalid);
    CHECK_FALSE(central.pool.loaned(central.pool.buffer(0).handle));
    CHECK(central.stored() == "old");
    CHECK(central.write(1, std::string(244, 'x')) == Status::ok);
    CHECK(central.stored() == std::string(244, 'x'));
    REQUIRE(ble.read(central.next(1), kUnknown, central.pool.buffer(1),
                     central.transfers.receiver()) == Status::ok);
    ble.poll();
    CHECK(central.transfers.all.back().bytes == 512);

    central.subscribe(1);
    CHECK_FALSE(ble.notify(kUnknown, {1})); // Another characteristic.
    CHECK_FALSE(ble.notify(kData, Bytes(245, 1)));
    for (std::size_t index = 0; index < ScriptedBle::notification_capacity; ++index) {
        CHECK(ble.notify(kData, Bytes(244, 1)));
    }
    CHECK_FALSE(ble.notify(kData, {1}));

    const auto limit = [&central](std::uint16_t mtu) {
        return ScriptedBle(central.pool, central.clock, kPeer, mtu).transfer_limit();
    };
    CHECK(limit(0) == 20);
    CHECK(limit(100) == 97);
    CHECK(limit(0xffff) == 512); // A value is never larger, even with MTU 517.
}

TEST_CASE("a scripted disconnect loses the link like any other loss") {
    Central central;
    auto &ble = central.ble;
    REQUIRE(central.connect(1) == Status::ok);
    central.subscribe(1);
    REQUIRE(central.wait(1, 1) == Status::ok);
    SUBCASE("transfer") {
        ble.script.push({Status::disconnected, 0});
        CHECK(central.write(1, "x") == Status::disconnected);
    }
    SUBCASE("control") {
        ble.script.push({Status::disconnected, 0});
        REQUIRE(ble.set_notifications(central.next(1), kData, true, central.controls.receiver()) ==
                Status::ok);
        ble.poll();
        CHECK(central.controls.all.back().status == Status::disconnected);
    }
    SUBCASE("checkpoint") {
        ble.lose_link_at(BleLoss{1, BleLoss::Checkpoint::after_effect});
        CHECK(central.write(1, "x") == Status::disconnected);
    }
    CHECK(central.transfers.all.back().result.status == Status::disconnected);
    CHECK_FALSE(central.pool.loaned(central.pool.buffer(1).handle)); // The waiting read ended.
    const auto delivered = central.transfers.count();
    CHECK(central.write(1, "y") == Status::disconnected);
    CHECK(central.transfers.count() == delivered); // Rejected at once.
    CHECK_FALSE(ble.notify(kData, {1}));
    CHECK(central.connect(2) == Status::ok);
}

TEST_CASE("unsubscribing drops queued notifications and ends the waiting read") {
    Central central;
    auto &ble = central.ble;
    REQUIRE(central.connect(1) == Status::ok);
    central.subscribe(1);
    REQUIRE(ble.notify(kData, {'o', 'l', 'd'}));
    central.subscribe(1, false);
    central.subscribe(1);
    REQUIRE(central.wait(1, 1) == Status::ok);
    ble.poll();
    CHECK(central.transfers.count() == 0); // The old one is gone.
    central.subscribe(1, false);
    REQUIRE(central.transfers.count() == 1);
    CHECK(central.transfers.status(0) == Status::cancelled);
    central.subscribe(1);
    REQUIRE(ble.notify(kData, {'n', 'e', 'w'}));
    REQUIRE(central.wait(1, 1) == Status::ok);
    ble.poll();
    CHECK(text(central.pool, central.transfers.all.back()) == "new");
}

TEST_CASE("a newer generation never strands the BLE link") {
    Central central;
    auto &ble = central.ble;
    REQUIRE(ble.connect(request(2, 1), kPeer, central.controls.receiver()) == Status::ok);
    const auto refused = [&](std::uint64_t sequence) {
        CHECK(ble.scan(request(3, sequence), central.scans.receiver()) == Status::busy);
        CHECK(ble.disconnect(request(3, sequence), {1}, central.controls.receiver()) ==
              Status::invalid);
        CHECK(ble.connect(request(3, sequence), kPeer, central.controls.receiver()) ==
              Status::busy);
    };
    refused(1); // The connect is pending.
    ble.poll();
    REQUIRE(central.controls.status(0) == Status::ok);
    refused(1);
    central.sequence = 1;
    CHECK(central.write(2, "live") == Status::ok);
    REQUIRE(ble.disconnect(central.next(2), {1}, central.controls.receiver()) == Status::ok);
    ble.poll();
    CHECK(central.write(2, "still live") == Status::ok); // Only generation 1 was fenced.
    REQUIRE(ble.disconnect(request(3, 1), {2}, central.controls.receiver()) == Status::ok);
    ble.poll();
    CHECK(central.controls.all.back().status == Status::ok);
    REQUIRE(ble.connect(request(3, 2), kPeer, central.controls.receiver()) == Status::ok);
    ble.poll();
    CHECK(central.controls.all.back().status == Status::ok);
}

TEST_CASE("a BLE connect that comes up late leaves no link behind") {
    TickingClock clock;
    mikrobi::host::BufferPool pool{1, 1, 32};
    ScriptedBle ble(pool, clock, kPeer);
    Events<mikrobi::hal::Completion> controls;
    Events<mikrobi::hal::BufferCompletion> transfers;
    clock.tick(1);
    bool late = false;
    // One microsecond more each time, so one of the connects completes exactly at its deadline.
    for (std::uint64_t generation = 1; generation < 12; ++generation) {
        const auto start = clock.now().us;
        REQUIRE(ble.connect(request(generation, 1, start + 3 + generation), kPeer,
                            controls.receiver()) == Status::ok);
        ble.poll();
        REQUIRE(controls.count() == generation);
        const auto status = controls.status(generation - 1);
        const auto usable =
            ble.read(request(generation, 2), kUnknown, pool.buffer(0), transfers.receiver());
        if (status == Status::ok) {
            REQUIRE(usable == Status::ok);
            REQUIRE(late);
            break;
        }
        REQUIRE(status == Status::timed_out);
        REQUIRE(usable == Status::disconnected);
        late = true;
    }
    REQUIRE(controls.status(controls.count() - 1) == Status::ok);
    ble.poll();
    CHECK(transfers.count() == 1);
}

TEST_CASE("a cancelled BLE connect has to return before the next one") {
    Central central;
    auto &ble = central.ble;
    REQUIRE(ble.connect(central.next(1), kPeer, central.controls.receiver()) == Status::ok);
    ble.cancel({1});
    CHECK(ble.connect(request(2, 1), kPeer, central.controls.receiver()) == Status::busy);
    ble.poll();
    CHECK(central.controls.status(0) == Status::cancelled);
    REQUIRE(central.connect(2) == Status::ok);
    CHECK(central.write(2, "new") == Status::ok);
}

TEST_CASE("the BLE link counts as occupied until its old work has returned") {
    const auto retire = [](Central &central, int how) {
        if (how == 0) {
            central.ble.cancel({1});
        } else if (how == 1) {
            central.ble.lose_link();
        } else {
            REQUIRE(central.ble.disconnect(request(2, 1), {1}, central.controls.receiver()) ==
                    Status::ok);
        }
    };
    for (int how = 0; how < 6; ++how) {
        CAPTURE(how);
        Central central;
        auto &ble = central.ble;
        REQUIRE(central.connect(1) == Status::ok);
        if (how < 3) {
            REQUIRE(ble.read(central.next(1), kData, central.pool.buffer(0),
                             central.transfers.receiver()) == Status::ok);
        } else {
            central.subscribe(1);
            REQUIRE(central.wait(1, 0) == Status::ok);
        }
        retire(central, how % 3);
        REQUIRE(central.pool.loaned(central.pool.buffer(0).handle));
        CHECK(ble.connect(request(3, 1), kPeer, central.controls.receiver()) == Status::busy);
        CHECK(ble.scan(request(3, 1), central.scans.receiver()) == Status::busy);
        ble.poll();
        REQUIRE(central.transfers.count() == 1);
        CHECK(ble.scan(request(3, 1), central.scans.receiver()) == Status::ok);
        CHECK(ble.connect(request(3, 2), kPeer, central.controls.receiver()) == Status::ok);
        REQUIRE(ble.advertise({1}));
        ble.poll();
        CHECK(central.controls.all.back().status == Status::ok);
    }
}

TEST_CASE("a BLE fence whose drain ends late times out") {
    for (const std::uint64_t until : {99U, 100U}) {
        Central central;
        REQUIRE(central.connect(1) == Status::ok);
        SlowEvents<mikrobi::hal::BufferCompletion> slow{central.clock, until};
        REQUIRE(central.ble.read(central.next(1), kData, central.pool.buffer(0), slow.receiver()) ==
                Status::ok);
        REQUIRE(central.ble.disconnect(request(2, 1, 100), {1}, central.controls.receiver()) ==
                Status::ok);
        central.ble.poll();
        REQUIRE(slow.count == 1);
        REQUIRE(central.controls.count() == 2);
        CHECK(central.controls.status(1) == (until < 100 ? Status::ok : Status::timed_out));
    }
}

TEST_CASE("a late BLE scan or notification read consumes nothing") {
    TickingClock clock;
    mikrobi::host::BufferPool pool{1, 1, 32};
    ScriptedBle ble(pool, clock, kPeer);
    Events<mikrobi::hal::BleScanResult> scans;
    Events<mikrobi::hal::Completion> controls;
    Events<mikrobi::hal::BufferCompletion> transfers;
    REQUIRE(ble.advertise({7}));
    REQUIRE(ble.set_value(kData, {}));
    REQUIRE(ble.connect(request(1, 1), kPeer, controls.receiver()) == Status::ok);
    ble.poll();
    REQUIRE(ble.set_notifications(request(1, 2), kData, true, controls.receiver()) == Status::ok);
    ble.poll();
    REQUIRE(ble.notify(kData, {'n'}));
    // Growing allowances: every read times out, the last of them with its result at hand, until
    // the first one that is in time still finds the data.
    std::uint64_t sequence = 3;
    clock.tick(1);
    const auto until_ok = [&](auto submit, const auto &events) {
        for (std::uint64_t allowance = 3; allowance < 40; ++allowance) {
            const auto before = events.count();
            if (submit(request(1, sequence, clock.now().us + allowance)) != Status::ok) {
                continue;
            }
            ++sequence;
            ble.poll();
            REQUIRE(events.count() == before + 1);
            if (events.status(before) == Status::ok) {
                return before;
            }
            REQUIRE(events.status(before) == Status::timed_out);
        }
        return std::size_t{0};
    };
    CHECK(until_ok([&](auto next) { return ble.scan(next, scans.receiver()); }, scans) > 0);
    CHECK(scans.all.back().bytes == 1);
    CHECK(until_ok(
              [&](auto next) {
                  return ble.next_notification(next, kData, pool.buffer(0), transfers.receiver());
              },
              transfers) > 0);
    CHECK(text(pool, transfers.all.back()) == "n");
}
