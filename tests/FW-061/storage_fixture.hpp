#ifndef MIKROBI_TESTS_FW061_STORAGE_FIXTURE_HPP
#define MIKROBI_TESTS_FW061_STORAGE_FIXTURE_HPP

#include <memory>
#include <string>

#include <doctest.h>

#include "clocks.hpp"
#include "file_storage.hpp"
#include "support.hpp"

namespace mikrobi::test {

// One boot of a simulated device over a root directory. Destroying it is a restart.
struct Device {
    static constexpr std::uint32_t flash_bytes = 2 * host::FlashRegion::sector_bytes;

    explicit Device(const std::string &root, host::StorageHook hook = {})
        : storage(host::FileStorage::open({root, flash_bytes, std::move(hook)}, pool, clock)) {}

    hal::Request next(std::uint64_t due_us = kLate) noexcept {
        return request(1, ++sequence, due_us);
    }

    // Poll until the number of callbacks grows. Storage steps are synchronous, so 64 is ample.
    template <typename Event> hal::Status finish(const Events<Event> &events) {
        const auto before = events.count();
        for (int step = 0; step < 64 && events.count() == before; ++step) {
            storage->poll();
        }
        REQUIRE(events.count() == before + 1);
        return events.status(before);
    }

    hal::Status write(std::uint32_t key, const std::string &value, std::uint64_t due_us = kLate) {
        const auto buffer = slot(pool, 0, value.size());
        fill(pool, buffer, value);
        const auto accepted =
            storage->write_record(next(due_us), {key}, buffer, transfers.receiver());
        return accepted == hal::Status::ok ? finish(transfers) : accepted;
    }

    // The value, or the status name in angle brackets.
    std::string read(std::uint32_t key) {
        REQUIRE(storage->read_record(next(), {key}, pool.buffer(1), transfers.receiver()) ==
                hal::Status::ok);
        const auto status = finish(transfers);
        if (status == hal::Status::ok) {
            return text(pool, transfers.all.back());
        }
        CHECK(transfers.all.back().bytes == 0);
        return status == hal::Status::not_found  ? "<not_found>"
               : status == hal::Status::corrupt  ? "<corrupt>"
               : status == hal::Status::io_error ? "<io_error>"
                                                 : "<other>";
    }

    host::SteppedClock clock;
    host::BufferPool pool{1, 4, 1024};
    std::unique_ptr<host::FileStorage> storage;
    Events<hal::BufferCompletion> transfers;
    Events<hal::Completion> erases;
    std::uint64_t sequence = 0;
};

} // namespace mikrobi::test

#endif
