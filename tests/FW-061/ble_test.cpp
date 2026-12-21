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
    mikrobi::host::BufferPool pool{1, 3, 32};
    ScriptedBle ble{pool, clock, kPeer};
    Events<mikrobi::hal::BleScanResult> scans;
    Events<mikrobi::hal::Completion> controls;
    Events<mikrobi::hal::BufferCompletion> transfers;
    std::uint64_t sequence = 0;

    Central() { ble.set_value(kData, {'o', 'l', 'd'}); }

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
    std::string stored() const {
        const auto *bytes = ble.value(kData);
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
    ble.advertise({9, 8, 7});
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
    ble.notify(kData, {'l', 'o', 's', 't'}); // Nobody subscribed.
    REQUIRE(ble.set_notifications(central.next(1), kData, true, central.controls.receiver()) ==
            Status::ok);
    ble.poll();
    REQUIRE(ble.next_notification(central.next(1), kData, central.pool.buffer(1), receiver) ==
            Status::ok);
    ble.poll();
    CHECK(central.transfers.count() == 3);
    ble.notify(kData, {'h', 'i'});
    ble.poll();
    REQUIRE(central.transfers.count() == 4);
    CHECK(text(central.pool, central.transfers.all[3]) == "hi");
}

TEST_CASE("BLE loss at a checkpoint decides whether the peer kept the write") {
    for (const auto checkpoint :
         {BleLoss::Checkpoint::before_effect, BleLoss::Checkpoint::after_effect}) {
        Central central;
        central.ble.lose_link_at({1, checkpoint});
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
