#ifndef MIKROBI_HOST_PLATFORM_ROBOT_ROOT_HPP
#define MIKROBI_HOST_PLATFORM_ROBOT_ROOT_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "mikrobi/hal/types.hpp"
#include "storage_faults.hpp"
#include "unique_fd.hpp"

namespace mikrobi::host {

// Exit code of the process when the host cannot establish a requested crash state.
constexpr int kSimulationStopped = 70;

// The only door from the simulator to the file system: one existing directory per robot.
//
// open accepts an absolute path without `.`, `..`, empty or symlink components. It refuses the
// user's home directory, anything inside it and anything that contains it, as well as a root that
// another open RobotRoot holds. Files are then reached by name relative to the held directory
// descriptor, so later renames or links outside cannot redirect access. A name has to be a single
// path component, otherwise it is invalid. A name that is a symlink, a hard link or not a regular
// file reads as corrupt. A failure to look, such as a missing descriptor, is io_error: it says
// nothing about the file, so it must never read as not_found or corrupt.
class RobotRoot {
  public:
    static std::optional<RobotRoot> open(const std::string &path);

    // Copy a whole file into output. On failure `bytes` is zero.
    hal::Status read(const char *name, std::uint8_t *output, std::uint32_t capacity,
                     std::uint32_t &bytes) const noexcept;

    // Publish a complete file or keep the previous one. The modelled steps sync the data before
    // the rename and the directory after it. The status is ok exactly if the file was published.
    // After that only durability can fail: a power loss can still bring back the old file. Until
    // then the old file has a second name, which needs a file system with hard links. A name that
    // read would refuse is not replaced and fails with the same status. If the host cannot undo
    // the rename for power_loss_unpublished, the process ends with kSimulationStopped.
    struct Replacement {
        hal::Status status = hal::Status::io_error; // unavailable for an earlier power loss.
        bool durable = false;
        bool power_lost = false;
    };
    Replacement replace(const char *name, const std::uint8_t *data, std::size_t size,
                        const StorageHook &before_step) const;

    // Open an existing regular file for in-place access.
    hal::Status open_file(const char *name, int access, UniqueFd &file) const noexcept;

  private:
    hal::Status secure_previous(const char *name, bool &exists) const noexcept;
    explicit RobotRoot(UniqueFd directory) noexcept : directory_(std::move(directory)) {}
    UniqueFd directory_;
};

} // namespace mikrobi::host

#endif
