#include "flash_region.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <vector>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::host {

using hal::Status;

namespace {
constexpr const char *kFileName = "flash";
constexpr std::uint8_t kErased = 0xff;
} // namespace

std::optional<FlashRegion> FlashRegion::open(const RobotRoot &root, std::uint32_t bytes) {
    if (bytes == 0 || bytes % sector_bytes != 0) {
        return std::nullopt;
    }
    UniqueFd file;
    auto status = root.open_file(kFileName, O_RDWR, file);
    if (status == Status::not_found) {
        const std::vector<std::uint8_t> erased(bytes, kErased);
        status = root.replace(kFileName, erased.data(), erased.size(), {});
        if (status == Status::ok) {
            status = root.open_file(kFileName, O_RDWR, file);
        }
    }
    struct stat info{};
    if (status != Status::ok || ::fstat(file.get(), &info) != 0 ||
        info.st_size != static_cast<off_t>(bytes)) {
        return std::nullopt;
    }
    return FlashRegion{std::move(file), bytes};
}

Status FlashRegion::read(std::uint32_t offset, std::uint8_t *output,
                         std::uint32_t count) const noexcept {
    const auto result = ::pread(file_.get(), output, count, static_cast<off_t>(offset));
    return result == static_cast<ssize_t>(count) ? Status::ok : Status::io_error;
}

Status FlashRegion::program_page(std::uint32_t offset, const std::uint8_t *input,
                                 std::uint32_t count, const StorageHook &before_step) const {
    MIKROBI_REQUIRE(offset % page_bytes + count <= page_bytes);
    const auto fault = before_step ? before_step(StorageStep::program_page) : StepFault::none;
    std::array<std::uint8_t, page_bytes> page{};
    if (const auto status = read(offset, page.data(), count); status != Status::ok) {
        return status;
    }
    std::transform(
        input, input + count, page.begin(), page.begin(),
        [](std::uint8_t next, std::uint8_t old) { return static_cast<std::uint8_t>(next & old); });
    return write(offset, page.data(), count, fault);
}

Status FlashRegion::erase_sector(std::uint32_t offset, const StorageHook &before_step) const {
    MIKROBI_REQUIRE(offset % sector_bytes == 0);
    const auto fault = before_step ? before_step(StorageStep::erase_sector) : StepFault::none;
    std::array<std::uint8_t, sector_bytes> erased{};
    erased.fill(kErased);
    return write(offset, erased.data(), sector_bytes, fault);
}

Status FlashRegion::write(std::uint32_t offset, const std::uint8_t *input, std::uint32_t count,
                          StepFault fault) const noexcept {
    if (fault == StepFault::io_error || fault == StepFault::no_space) {
        return Status::io_error;
    }
    const auto size = fault == StepFault::power_loss ? count / 2 : count;
    const auto written = ::pwrite(file_.get(), input, size, static_cast<off_t>(offset));
    if (fault == StepFault::power_loss) {
        return Status::unavailable;
    }
    return written == static_cast<ssize_t>(count) ? Status::ok : Status::io_error;
}

} // namespace mikrobi::host
