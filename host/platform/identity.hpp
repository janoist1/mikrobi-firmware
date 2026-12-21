#ifndef MIKROBI_HOST_PLATFORM_IDENTITY_HPP
#define MIKROBI_HOST_PLATFORM_IDENTITY_HPP

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace mikrobi::host {

// Names one identity in the composition's vault. It reveals neither the credential nor a file.
// A default handle names nothing.
class IdentityHandle {
  public:
    IdentityHandle() = default;
    friend bool operator==(IdentityHandle left, IdentityHandle right) noexcept {
        return left.index_ == right.index_;
    }

  private:
    friend class IdentityVault;
    explicit IdentityHandle(std::size_t index) noexcept : index_(index) {}
    std::size_t index_ = 0;
};

// Holds host credentials in memory, injected at composition. Settings storage has no access to
// it, so replacing or restarting a robot root neither changes nor leaks an identity.
class IdentityVault {
  public:
    IdentityVault() = default;
    IdentityVault(const IdentityVault &) = delete;
    IdentityVault &operator=(const IdentityVault &) = delete;

    IdentityHandle add(std::string secret) {
        credentials_.push_back(std::move(secret));
        return IdentityHandle{credentials_.size()};
    }

    // For the adapter that authenticates the robot. Null for a handle that names nothing here.
    // The pointer is valid until the next add.
    const std::string *credential(IdentityHandle handle) const noexcept {
        const auto known = handle.index_ != 0 && handle.index_ <= credentials_.size();
        return known ? &credentials_[handle.index_ - 1] : nullptr;
    }

  private:
    std::vector<std::string> credentials_;
};

} // namespace mikrobi::host

#endif
