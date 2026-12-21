#ifndef MIKROBI_STORE_IDENTITY_HPP
#define MIKROBI_STORE_IDENTITY_HPP

#include <cstdint>

namespace mikrobi::store {

enum class IdentityPresence : std::uint8_t { absent, present, unavailable };

// Composition owns the adapters and keeps them alive while consumers borrow their
// scope-specific interface. A query returns presence or availability only. Credential
// material and platform handles stay behind the owning adapter.
template <typename Scope> class IdentityPort {
  public:
    virtual ~IdentityPort() = default;
    IdentityPort(const IdentityPort &) = delete;
    IdentityPort &operator=(const IdentityPort &) = delete;

    IdentityPresence presence() const noexcept {
        const auto code = probe_presence_code();
        if (code == static_cast<std::uint8_t>(IdentityPresence::present) ||
            code == static_cast<std::uint8_t>(IdentityPresence::absent)) {
            return static_cast<IdentityPresence>(code);
        }
        return IdentityPresence::unavailable;
    }

  protected:
    IdentityPort() = default;

  private:
    // Adapters report a numeric presence code. The public query validates it before exposure.
    virtual std::uint8_t probe_presence_code() const noexcept = 0;
};

struct NativeIdentityScope;
struct LegacyRescueIdentityScope;
using NativeIdentity = IdentityPort<NativeIdentityScope>;
using LegacyRescueIdentity = IdentityPort<LegacyRescueIdentityScope>;

} // namespace mikrobi::store

#endif
