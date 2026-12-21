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
