#include "flash_region.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <vector>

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
        status = root.replace(kFileName, erased.data(), erased.size(), {}).status;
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

Status FlashRegion::read(std::uint32_t offset, std::uint8_t *output, std::uint32_t count,
                         std::uint32_t &done) const noexcept {
    done = 0;
    if (!contains(offset, count)) {
        return Status::invalid;
    }
    while (done < count) {
        const auto result = ::pread(file_.get(), output + done, count - done,
                                    static_cast<off_t>(offset) + static_cast<off_t>(done));
        if (result < 0 && errno == EINTR) {
            continue;
        }
        if (result <= 0) {
            return Status::io_error;
        }
        done += static_cast<std::uint32_t>(result);
    }
    return Status::ok;
}

Status FlashRegion::program_page(std::uint32_t offset, const std::uint8_t *input,
                                 std::uint32_t count, const StorageHook &before_step) const {
    if (!contains(offset, count) || count > page_bytes - offset % page_bytes) {
        return Status::invalid;
    }
    const auto fault = before_step ? before_step(StorageStep::program_page) : StepFault::none;
    std::array<std::uint8_t, page_bytes> page{};
    std::uint32_t done = 0;
    if (const auto status = read(offset, page.data(), count, done); status != Status::ok) {
        return status;
    }
    std::transform(
        input, input + count, page.begin(), page.begin(),
        [](std::uint8_t next, std::uint8_t old) { return static_cast<std::uint8_t>(next & old); });
    return write(offset, page.data(), count, fault);
}

Status FlashRegion::erase_sector(std::uint32_t offset, const StorageHook &before_step) const {
    if (!contains(offset, sector_bytes) || offset % sector_bytes != 0) {
        return Status::invalid;
    }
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
    const auto power_lost =
        fault == StepFault::power_loss || fault == StepFault::power_loss_unpublished;
    const auto size = power_lost ? count / 2 : count;
    for (std::uint32_t done = 0; done < size;) {
        const auto result = ::pwrite(file_.get(), input + done, size - done,
                                     static_cast<off_t>(offset) + static_cast<off_t>(done));
        if (result < 0 && errno == EINTR) {
            continue;
        }
        if (result <= 0) {
            return power_lost ? Status::unavailable : Status::io_error;
        }
        done += static_cast<std::uint32_t>(result);
    }
    return power_lost ? Status::unavailable : Status::ok;
}

} // namespace mikrobi::host
