#include "robot_root.hpp"

#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace mikrobi::host {

using hal::Status;

namespace {

constexpr int kDirectoryFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr const char *kTempName = "pending.tmp"; // Commits are serialized, so one is enough.

// Identity comparison also catches case-insensitive names and bind mounts.
struct FileId {
    dev_t device;
    ino_t inode;
    bool operator==(const FileId &other) const noexcept {
        return device == other.device && inode == other.inode;
    }
};

bool append_id(const std::string &path, std::vector<FileId> &ids) {
    struct stat info{};
    if (::stat(path.c_str(), &info) != 0) {
        return false;
    }
    ids.push_back({info.st_dev, info.st_ino});
    return true;
}

struct ProtectedHomes {
    std::vector<FileId> homes;
    std::vector<FileId> ancestors;

    // False if a home may exist but cannot be identified. Looks up metadata only. A service
    // account whose home is `/` has nothing to protect.
    bool add(const char *home) {
        std::array<char, PATH_MAX> resolved{};
        if (home == nullptr) {
            return true;
        }
        if (::realpath(home, resolved.data()) == nullptr) {
            return errno == ENOENT || errno == ENOTDIR;
        }
        std::string path = resolved.data();
        if (path == "/") {
            return true;
        }
        auto known = append_id(path, homes);
        while (path.size() > 1) {
            path.resize(std::max<std::size_t>(path.rfind('/'), 1));
            known = append_id(path, ancestors) && known;
        }
        return known;
    }
};

std::optional<ProtectedHomes> protected_homes() {
    ProtectedHomes result;
    passwd entry{};
    passwd *found = nullptr;
    std::array<char, 16'384> text{};
    // POSIX allows some of these codes for an account without an entry.
    const auto error = ::getpwuid_r(::getuid(), &entry, text.data(), text.size(), &found);
    const auto looked_up = error == 0 || error == ENOENT || error == ESRCH;
    if (!looked_up || !result.add(std::getenv("HOME")) ||
        !result.add(found != nullptr ? found->pw_dir : nullptr)) {
        return std::nullopt;
    }
    return result;
}

bool matches(const std::vector<FileId> &ids, int fd) {
    struct stat info{};
    return ::fstat(fd, &info) != 0 ||
           std::find(ids.begin(), ids.end(), FileId{info.st_dev, info.st_ino}) != ids.end();
}

// Descend from `/` without following links. Stop at a home before looking inside it.
UniqueFd walk(const std::string &path, const std::vector<FileId> &homes) {
    UniqueFd directory(::open("/", kDirectoryFlags));
    for (std::size_t begin = 1; begin <= path.size();) {
        const auto end = std::min(path.find('/', begin), path.size());
        const auto name = path.substr(begin, end - begin);
        if (name.empty() || name == "." || name == "..") {
            return UniqueFd{};
        }
        directory = UniqueFd{::openat(directory.get(), name.c_str(), kDirectoryFlags)};
        if (!directory || matches(homes, directory.get())) {
            return UniqueFd{};
        }
        begin = end + 1;
    }
    return directory;
}

// The temporary file belongs to replace.
bool valid_name(const char *name) noexcept {
    if (name == nullptr) {
        return false;
    }
    const std::string_view text(name);
    return !text.empty() && text != "." && text != ".." && text != kTempName &&
           text.find('/') == std::string_view::npos;
}

// What a failed open says about the name: it is absent, it is no plain file, or nothing at all.
Status open_status(int error) noexcept {
    switch (error) {
    case ENOENT:
        return Status::not_found;
    case ELOOP:      // A symlink, because of O_NOFOLLOW.
    case EISDIR:     // A directory opened for writing.
    case ENXIO:      // A FIFO without a reader or a socket.
    case EOPNOTSUPP: // A socket on macOS.
        return Status::corrupt;
    default:
        return Status::io_error;
    }
}

Status status_from_errno() noexcept {
    return errno == ENOSPC || errno == EDQUOT ? Status::no_space : Status::io_error;
}

Status status_of(StepFault fault) noexcept {
    switch (fault) {
    case StepFault::none:
        return Status::ok;
    case StepFault::io_error:
        return Status::io_error;
    case StepFault::no_space:
        return Status::no_space;
    case StepFault::expired:
        return Status::timed_out;
    case StepFault::power_loss:
    case StepFault::power_loss_unpublished:
        break;
    }
    return Status::unavailable;
}

bool write_all(int fd, const std::uint8_t *data, std::size_t size) noexcept {
    while (size > 0) {
        const auto written = ::write(fd, data, size);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return false;
        }
        data += written;
        size -= static_cast<std::size_t>(written);
    }
    return true;
}

} // namespace

std::optional<RobotRoot> RobotRoot::open(const std::string &path) {
    if (path.size() < 2 || path.front() != '/' || path.find('\0') != std::string::npos) {
        return std::nullopt;
    }
    const auto homes = protected_homes();
    if (!homes) {
        return std::nullopt;
    }
    auto directory = walk(path, homes->homes);
    if (!directory || matches(homes->ancestors, directory.get()) ||
        ::flock(directory.get(), LOCK_EX | LOCK_NB) != 0) {
        return std::nullopt;
    }
    // A crash can leave an unpublished file behind. It never held a committed record.
    if (::unlinkat(directory.get(), kTempName, 0) != 0 && errno != ENOENT) {
        return std::nullopt;
    }
    return RobotRoot{std::move(directory)};
}

Status RobotRoot::open_file(const char *name, int access, UniqueFd &file) const noexcept {
    if (!valid_name(name)) {
        return Status::invalid;
    }
    // O_NONBLOCK keeps a planted FIFO from hanging the owner.
    const auto fd = ::openat(directory_.get(), name, access | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return open_status(errno);
    }
    file.reset(fd);
    struct stat info{};
    if (::fstat(fd, &info) != 0) {
        return Status::io_error;
    }
    return S_ISREG(info.st_mode) && info.st_nlink == 1 ? Status::ok : Status::corrupt;
}

Status RobotRoot::read(const char *name, std::uint8_t *output, std::uint32_t capacity,
                       std::uint32_t &bytes) const noexcept {
    bytes = 0;
    UniqueFd file;
    if (const auto status = open_file(name, O_RDONLY, file); status != Status::ok) {
        return status;
    }
    struct stat info{};
    if (::fstat(file.get(), &info) != 0) {
        return Status::io_error;
    }
    if (info.st_size > static_cast<off_t>(capacity)) {
        return Status::no_space;
    }
    const auto size = static_cast<std::uint32_t>(info.st_size);
    for (std::uint32_t done = 0; done < size;) {
        const auto count = ::read(file.get(), output + done, size - done);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return Status::io_error;
        }
        done += static_cast<std::uint32_t>(count);
    }
    bytes = size;
    return Status::ok;
}

RobotRoot::Replacement RobotRoot::replace(const char *name, const std::uint8_t *data,
                                          std::size_t size, const StorageHook &before_step) const {
    if (!valid_name(name)) {
        return {Status::invalid, false, false};
    }
    const auto root = directory_.get();
    UniqueFd temp;
    UniqueFd previous; // Keeps the replaced contents readable for undo_publication.
    bool synced = false;
    auto fault = StepFault::none;
    const auto run = [&](StorageStep step, auto action) {
        fault = before_step ? before_step(step) : StepFault::none;
        if (fault == StepFault::none) {
            return action() ? Status::ok : status_from_errno();
        }
        // Model the disk after the crash: bytes that were never synced may be missing.
        if (status_of(fault) == Status::unavailable && temp && !synced) {
            static_cast<void>(write_all(temp.get(), data, size / 2));
            static_cast<void>(::ftruncate(temp.get(), static_cast<off_t>(size / 2)));
        }
        return status_of(fault);
    };

    auto status = run(StorageStep::create_temp, [&] {
        static_cast<void>(::unlinkat(root, kTempName, 0));
        temp = UniqueFd{
            ::openat(root, kTempName, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
        return static_cast<bool>(temp);
    });
    if (status == Status::ok) {
        status = run(StorageStep::write_temp, [&] { return write_all(temp.get(), data, size); });
    }
    if (status == Status::ok) {
        status = run(StorageStep::sync_temp, [&] { return synced = true; });
    }
    if (status == Status::ok) {
        status = run(StorageStep::publish, [&] {
            static_cast<void>(open_file(name, O_RDONLY, previous));
            return ::renameat(root, kTempName, root, name) == 0;
        });
    }
    if (status != Status::ok) {
        const auto power_lost = status == Status::unavailable;
        if (!power_lost) {
            static_cast<void>(::unlinkat(root, kTempName, 0));
        }
        return {status, false, power_lost};
    }
    const auto sync = run(StorageStep::sync_root, [] { return true; });
    if (fault == StepFault::power_loss_unpublished) {
        undo_publication(name, previous);
    }
    return {Status::ok, sync == Status::ok, sync == Status::unavailable};
}

// The simulated directory comes back without the rename.
void RobotRoot::undo_publication(const char *name, const UniqueFd &previous) const noexcept {
    const auto root = directory_.get();
    static_cast<void>(::unlinkat(root, name, 0));
    if (!previous) {
        return;
    }
    const UniqueFd restored(
        ::openat(root, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    std::array<std::uint8_t, 4096> chunk{};
    for (auto count = ::read(previous.get(), chunk.data(), chunk.size()); count > 0;
         count = ::read(previous.get(), chunk.data(), chunk.size())) {
        static_cast<void>(write_all(restored.get(), chunk.data(), static_cast<std::size_t>(count)));
    }
}

} // namespace mikrobi::host
