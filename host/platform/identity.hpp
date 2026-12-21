#ifndef MIKROBI_HOST_PLATFORM_IDENTITY_HPP
#define MIKROBI_HOST_PLATFORM_IDENTITY_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mikrobi::host {

// Names one identity in the composition's vault. It reveals neither the credential nor a file.
// A default handle names nothing. A handle belongs to the one vault object that issued it.
class IdentityHandle {
  public:
    IdentityHandle() = default;
    friend bool operator==(IdentityHandle left, IdentityHandle right) noexcept {
        return left.vault_ == right.vault_ && left.index_ == right.index_;
    }

  private:
    friend class IdentityVault;
    IdentityHandle(std::uint64_t vault, std::size_t index) noexcept
        : vault_(vault), index_(index) {}
    std::uint64_t vault_ = 0;
    std::size_t index_ = 0;
};

// Holds host credentials in memory, injected at composition. Settings storage has no access to
// it, so replacing or restarting a robot root neither changes nor leaks an identity.
class IdentityVault {
  public:
    IdentityVault() noexcept : id_(next_id()) {}
    IdentityVault(const IdentityVault &) = delete;
    IdentityVault &operator=(const IdentityVault &) = delete;

    IdentityHandle add(std::string secret) {
        credentials_.push_back(std::move(secret));
        return {id_, credentials_.size()};
    }

    // For the adapter that authenticates the robot. Null for a handle that names nothing here,
    // including every handle of another vault, even one that is gone.
    // The pointer is valid until the next add.
    const std::string *credential(IdentityHandle handle) const noexcept {
        const auto known =
            handle.vault_ == id_ && handle.index_ != 0 && handle.index_ <= credentials_.size();
        return known ? &credentials_[handle.index_ - 1] : nullptr;
    }

  private:
    // Never reused within the process. Zero stays with the default handle.
    static std::uint64_t next_id() noexcept {
        static std::atomic<std::uint64_t> last{0};
        return ++last;
    }
    std::uint64_t id_;
    std::vector<std::string> credentials_;
};

} // namespace mikrobi::host

#endif
