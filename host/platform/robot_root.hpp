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

// The only door from the simulator to the file system: one existing directory per robot.
//
// open accepts an absolute path without `.`, `..`, empty or symlink components. It refuses the
// user's home directory, anything inside it and anything that contains it, as well as a root that
// another open RobotRoot holds. Files are then reached by name relative to the held directory
// descriptor, so later renames or links outside cannot redirect access. Names are chosen by the
// adapter and never come from the core. A name that is a symlink, a hard link or not a regular
// file reads as corrupt.
class RobotRoot {
  public:
    static std::optional<RobotRoot> open(const std::string &path);

    // Copy a whole file into output. On failure `bytes` is zero.
    hal::Status read(const char *name, std::uint8_t *output, std::uint32_t capacity,
                     std::uint32_t &bytes) const noexcept;

    // Durably publish a complete file or keep the previous one. Data is synced before the rename
    // and the directory after it. A failed directory sync returns io_error although the complete
    // new file is already visible: a later crash can bring back the complete old one.
    // A simulated power loss returns unavailable.
    hal::Status replace(const char *name, const std::uint8_t *data, std::size_t size,
                        const StorageHook &before_step) const;

    // Open an existing regular file for in-place access: ok, not_found or corrupt.
    hal::Status open_file(const char *name, int access, UniqueFd &file) const noexcept;

  private:
    explicit RobotRoot(UniqueFd directory) noexcept : directory_(std::move(directory)) {}
    UniqueFd directory_;
};

} // namespace mikrobi::host

#endif
