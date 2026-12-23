#include "mikrobi/tls/trusted_clock.hpp"

namespace mikrobi::tls {

bool TrustedClock::set(hal::WallTime utc) noexcept {
    if (!believable(utc.unix_us)) {
        ++refused_;
        return false;
    }
    offset_us_ = utc.unix_us - static_cast<std::int64_t>(monotonic_.now().us);
    known_ = true;
    return true;
}

} // namespace mikrobi::tls
