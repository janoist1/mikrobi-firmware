#ifndef MIKROBI_HOST_PLATFORM_FLASH_REGION_HPP
#define MIKROBI_HOST_PLATFORM_FLASH_REGION_HPP

#include <cstdint>
#include <optional>

#include "robot_root.hpp"

namespace mikrobi::host {

// NOR flash behavior over one file in the robot root. Erased bytes read 0xff, programming can
// only clear bits and erase works on whole sectors. A new region starts erased. A range outside
// the region or across the bounds of one step is invalid. The contents survive a simulated power
// loss, not a crash of the host itself.
class FlashRegion {
  public:
    static constexpr std::uint32_t page_bytes = 256;
    static constexpr std::uint32_t sector_bytes = 4096;

    // Empty unless `bytes` is a nonzero multiple of the sector size and matches an existing file.
    static std::optional<FlashRegion> open(const RobotRoot &root, std::uint32_t bytes);

    std::uint32_t bytes() const noexcept { return bytes_; }
    bool contains(std::uint32_t offset, std::uint32_t count) const noexcept {
        return count > 0 && offset < bytes_ && count <= bytes_ - offset;
    }
    // `done` is the prefix of the output that is valid, also after a failure.
    hal::Status read(std::uint32_t offset, std::uint8_t *output, std::uint32_t count,
                     std::uint32_t &done) const noexcept;
    // One step each, at most one page or exactly one sector. Power loss changes the first half.
    hal::Status program_page(std::uint32_t offset, const std::uint8_t *input, std::uint32_t count,
                             const StorageHook &before_step) const;
    hal::Status erase_sector(std::uint32_t offset, const StorageHook &before_step) const;

  private:
    FlashRegion(UniqueFd file, std::uint32_t bytes) noexcept
        : file_(std::move(file)), bytes_(bytes) {}
    hal::Status write(std::uint32_t offset, const std::uint8_t *input, std::uint32_t count,
                      StepFault fault) const noexcept;

    UniqueFd file_;
    std::uint32_t bytes_;
};

} // namespace mikrobi::host

#endif
