#include <doctest.h>

#include "storage_fixture.hpp"

using mikrobi::hal::Status;
using mikrobi::host::FlashRegion;
using mikrobi::host::StepFault;
using namespace mikrobi::test;

namespace {

constexpr auto kSector = FlashRegion::sector_bytes;
constexpr auto kPage = FlashRegion::page_bytes;
constexpr char kErased = '\xff';

Status program(Device &device, std::uint32_t offset, const std::string &value) {
    const auto buffer = slot(device.pool, 0, value.size());
    fill(device.pool, buffer, value);
    const auto accepted =
        device.storage->program_flash(device.next(), offset, buffer, device.transfers.receiver());
    return accepted == Status::ok ? device.finish(device.transfers) : accepted;
}

Status erase(Device &device, std::uint32_t offset, std::uint32_t bytes) {
    const auto accepted =
        device.storage->erase_flash(device.next(), {offset, bytes}, device.erases.receiver());
    return accepted == Status::ok ? device.finish(device.erases) : accepted;
}

std::string read(Device &device, std::uint32_t offset, std::uint32_t bytes) {
    REQUIRE(device.storage->read_flash(device.next(), offset, slot(device.pool, 1, bytes),
                                       device.transfers.receiver()) == Status::ok);
    REQUIRE(device.finish(device.transfers) == Status::ok);
    return text(device.pool, device.transfers.all.back());
}

} // namespace

TEST_CASE("flash programs clear bits, erases restore them and contents survive restart") {
    const TempDirectory temp;
    {
        Device device(temp.path());
        CHECK(read(device, 0, 4) == std::string(4, kErased));
        CHECK(program(device, 1, std::string(1, '\x0f')) == Status::ok);
        CHECK(program(device, 1, std::string(1, '\x3c')) == Status::ok);
        CHECK(program(device, kSector, "keep") == Status::ok);
    }
    Device device(temp.path());
    CHECK(read(device, 0, 3) == std::string{kErased, '\x0c', kErased});
    CHECK(erase(device, 0, kSector) == Status::ok);
    CHECK(read(device, 0, 3) == std::string(3, kErased));
    CHECK(read(device, kSector, 4) == "keep");
}

TEST_CASE("flash requests outside the region or off sector bounds are rejected") {
    const TempDirectory temp;
    Device device(temp.path());
    CHECK(program(device, Device::flash_bytes - 1, "ab") == Status::invalid);
    CHECK(program(device, 0xffff'fffe, "abcd") == Status::invalid); // The sum would wrap.
    CHECK(erase(device, 0, 2 * Device::flash_bytes) == Status::invalid);
    CHECK(erase(device, 0, 0) == Status::invalid);
    CHECK(erase(device, 1, kSector) == Status::unsupported);
    CHECK(erase(device, 0, kSector - 1) == Status::unsupported);
    CHECK(device.transfers.count() + device.erases.count() == 0);
}

TEST_CASE("power loss inside a flash step leaves a recoverable partial range") {
    const TempDirectory temp;
    const std::string image(3 * kPage, 'i');
    for (std::uint32_t page = 0; page < 3; ++page) {
        CAPTURE(page);
        {
            Device device(temp.path(),
                          mikrobi::host::storage_fault_at(page, StepFault::power_loss));
            CHECK(program(device, 0, image) == Status::unavailable);
            CHECK(device.transfers.all.back().bytes == page * kPage); // Whole pages only.
        }
        Device restarted(temp.path());
        const auto written = page * kPage + kPage / 2;
        CHECK(read(restarted, 0, 3 * kPage) ==
              image.substr(0, written) + std::string(3 * kPage - written, kErased));
        CHECK(erase(restarted, 0, kSector) == Status::ok);
        CHECK(program(restarted, 0, image) == Status::ok);
        CHECK(read(restarted, 0, 3 * kPage) == image);
        CHECK(erase(restarted, 0, kSector) == Status::ok);
    }
    REQUIRE(program(*std::make_unique<Device>(temp.path()), kSector / 2 - 2, "abcd") == Status::ok);
    {
        Device device(temp.path(), mikrobi::host::storage_fault_at(0, StepFault::power_loss));
        CHECK(erase(device, 0, kSector) == Status::unavailable);
    }
    Device restarted(temp.path());
    CHECK(read(restarted, kSector / 2 - 2, 4) == std::string{kErased, kErased, 'c', 'd'});
}

TEST_CASE("cancel between flash pages reports the completed prefix") {
    const TempDirectory temp;
    Device device(temp.path());
    const std::string image(3 * kPage, 'i');
    fill(device.pool, slot(device.pool, 0, image.size()), image);
    REQUIRE(device.storage->program_flash(device.next(), 0, slot(device.pool, 0, image.size()),
                                          device.transfers.receiver()) == Status::ok);
    REQUIRE(device.storage->erase_flash(device.next(), {kSector, kSector},
                                        device.erases.receiver()) == Status::ok);
    device.storage->poll();
    CHECK(device.transfers.count() == 0);
    device.storage->cancel({1});
    device.storage->poll();
    REQUIRE(device.transfers.count() == 1);
    CHECK(device.transfers.status(0) == Status::cancelled);
    CHECK(device.transfers.all[0].bytes == kPage);
    REQUIRE(device.erases.count() == 1);
    CHECK(device.erases.status(0) == Status::cancelled);
}

TEST_CASE("a short flash read reports the bytes that are valid") {
    const TempDirectory temp;
    Device device(temp.path());
    REQUIRE(program(device, kSector - 3, "abc") == Status::ok);
    std::filesystem::resize_file(temp.path() + "/flash", kSector);
    REQUIRE(device.storage->read_flash(device.next(), kSector - 3, slot(device.pool, 1, 9),
                                       device.transfers.receiver()) == Status::ok);
    CHECK(device.finish(device.transfers) == Status::io_error);
    CHECK(text(device.pool, device.transfers.all.back()) == "abc");
}

TEST_CASE("flash work that reaches its deadline inside a step times out with its prefix") {
    const TempDirectory temp;
    Device *running = nullptr;
    Device device(temp.path(), [&](mikrobi::host::StorageStep) {
        running->clock.advance(10);
        return StepFault::none;
    });
    running = &device;
    fill(device.pool, slot(device.pool, 0, 2 * kPage), std::string(2 * kPage, 'i'));
    REQUIRE(device.storage->program_flash(device.next(20), 0, slot(device.pool, 0, 2 * kPage),
                                          device.transfers.receiver()) == Status::ok);
    CHECK(device.finish(device.transfers) == Status::timed_out);
    CHECK(device.transfers.all.back().bytes == 2 * kPage); // All of it was programmed.
    REQUIRE(device.storage->erase_flash(device.next(30), {0, kSector}, device.erases.receiver()) ==
            Status::ok);
    CHECK(device.finish(device.erases) == Status::timed_out);
}

TEST_CASE("storage reads observe their deadline after the read") {
    const TempDirectory temp;
    TickingClock clock;
    mikrobi::host::BufferPool pool{1, 1, 16};
    auto storage = mikrobi::host::FileStorage::open({temp.path(), kSector, {}}, pool, clock);
    REQUIRE(storage);
    fill(pool, slot(pool, 0, 4), "data");
    Events<mikrobi::hal::BufferCompletion> events;
    REQUIRE(storage->write_record(request(1, 1), {1}, slot(pool, 0, 4), events.receiver()) ==
            Status::ok);
    storage->poll();
    clock.tick_us = 1;
    // Submission reads the clock at 0 and poll at 1, so only the completion is late.
    REQUIRE(storage->read_record(request(1, 2, 2), {1}, pool.buffer(0), events.receiver()) ==
            Status::ok);
    storage->poll();
    const auto start = clock.now().us;
    REQUIRE(storage->read_flash(request(1, 3, start + 3), 0, slot(pool, 0, 4), events.receiver()) ==
            Status::ok);
    storage->poll();
    REQUIRE(events.count() == 3);
    CHECK(events.status(1) == Status::timed_out);
    CHECK(events.all[1].bytes == 0); // A failed record read has no usable prefix.
    CHECK(events.status(2) == Status::timed_out);
    CHECK(events.all[2].bytes == 4);
}

TEST_CASE("flash helpers refuse a step that does not fit") {
    const TempDirectory temp;
    const auto root = mikrobi::host::RobotRoot::open(temp.path());
    REQUIRE(root);
    const auto flash = FlashRegion::open(*root, kSector);
    REQUIRE(flash);
    const std::vector<std::uint8_t> input(kSector, 0);
    std::vector<std::uint8_t> output(kSector);
    std::uint32_t done = 1;
    CHECK(flash->program_page(0, input.data(), kPage + 1, {}) == Status::invalid);
    CHECK(flash->program_page(1, input.data(), kPage, {}) == Status::invalid);
    CHECK(flash->program_page(kSector, input.data(), 1, {}) == Status::invalid);
    CHECK(flash->erase_sector(1, {}) == Status::invalid);
    CHECK(flash->erase_sector(kSector, {}) == Status::invalid);
    CHECK(flash->read(1, output.data(), kSector, done) == Status::invalid);
    CHECK(done == 0);
    CHECK(flash->read(0, output.data(), kSector, done) == Status::ok);
    CHECK(output == std::vector<std::uint8_t>(kSector, 0xff));
}
