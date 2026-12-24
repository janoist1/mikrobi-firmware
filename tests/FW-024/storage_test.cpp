#include <doctest.h>

#include "memory_records.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using hal::Status;
using store::RecordStorage;

namespace {
struct Desk {
    hal::Status write(std::uint64_t generation, std::uint64_t sequence, std::uint32_t bytes = 4,
                      std::uint64_t due = 10'000,
                      hal::BufferHandle handle = RecordStorage::handle) {
        return storage.write_record({{{generation}, sequence}, {{due}}}, {7}, {handle, bytes},
                                    {this, [](void *self, const auto &event) noexcept {
                                         static_cast<Desk *>(self)->events.push_back(event);
                                     }});
    }
    MemoryRecords records;
    ManualClock clock;
    store::RecordBuffer buffer{1, 2, 3, 4};
    RecordStorage storage{records, buffer, clock};
    std::vector<hal::BufferCompletion> events;
};
} // namespace

TEST_CASE("settings come back from the records after a restart") {
    MemoryRecords records;
    ManualClock clock;
    store::Settings settings;
    for (const std::uint8_t volume : {std::uint8_t{30}, std::uint8_t{70}, std::uint8_t{20}}) {
        store::RecordBuffer buffer{};
        RecordStorage storage(records, buffer, clock);
        store::Store store(storage, {1}, RecordStorage::handle, buffer);
        const auto finish = [&store] {
            while (store.busy()) {
                store.poll();
            }
            return store.diagnostics().last_result;
        };
        store.load({{clock.us + 1000}});
        CHECK(finish() == (records.kept.empty() ? Status::not_found : Status::ok));
        CHECK(store.settings().volume_percent == settings.volume_percent);
        settings.volume_percent = volume;
        store.save(settings, {{clock.us + 1000}});
        CHECK(finish() == Status::ok);
    }
    CHECK(records.kept.size() == 2);
}

TEST_CASE("a record operation ends once and only in poll") {
    Desk desk;
    REQUIRE(desk.write(1, 1) == Status::ok);
    CHECK(desk.write(1, 2) == Status::busy);
    CHECK(desk.records.writes == 0);
    desk.storage.poll();
    desk.storage.poll();
    REQUIRE(desk.events.size() == 1);
    CHECK(desk.events[0].result.status == Status::ok);
    CHECK(desk.events[0].bytes == 4);
    CHECK(desk.records.kept.at(7) == std::vector<std::uint8_t>{1, 2, 3, 4});
    desk.records.full = true;
    REQUIRE(desk.write(1, 2) == Status::ok);
    desk.storage.poll();
    CHECK(desk.events.at(1).result.status == Status::no_space);
    CHECK(desk.events[1].bytes == 0);
}

TEST_CASE("a cancelled or late record operation touches nothing") {
    Desk desk;
    REQUIRE(desk.write(1, 1) == Status::ok);
    desk.storage.cancel({1});
    desk.storage.poll();
    CHECK(desk.events.at(0).result.status == Status::cancelled);
    CHECK(desk.write(1, 2) == Status::stale);
    REQUIRE(desk.write(2, 1) == Status::ok);
    desk.clock.us = 10'000;
    desk.storage.poll();
    CHECK(desk.events.at(1).result.status == Status::timed_out);
    CHECK(desk.write(2, 2) == Status::timed_out);
    CHECK(desk.records.writes == 0);
}

TEST_CASE("wrong record requests are refused") {
    Desk desk;
    CHECK(desk.write(0, 1) == Status::invalid);
    CHECK(desk.write(1, 0) == Status::invalid);
    CHECK(desk.write(1, 1, 0) == Status::invalid);
    CHECK(desk.write(1, 1, store::record_capacity + 1) == Status::invalid);
    CHECK(desk.write(1, 1, 4, 10'000, {2, 0}) == Status::invalid);
    REQUIRE(desk.write(1, 1) == Status::ok);
    desk.storage.poll();
    CHECK(desk.write(1, 1) == Status::invalid);
    CHECK(desk.storage.read_flash({}, 0, {}, {}) == Status::unsupported);
    CHECK(desk.storage.program_flash({}, 0, {}, {}) == Status::unsupported);
    CHECK(desk.storage.erase_flash({}, {}, {}) == Status::unsupported);
    CHECK(desk.events.size() == 1);
}
