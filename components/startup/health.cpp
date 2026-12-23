#include "mikrobi/startup/health.hpp"

namespace mikrobi::startup {

bool Health::poll(const Vitals &vitals, hal::MonotonicTime now) noexcept {
    if (!vitals.audio) {
        calm_since_us_.reset();
    } else if (!calm_since_us_ || vitals.faults != faults_) {
        calm_since_us_ = now.us;
    }
    faults_ = vitals.faults;
    return calm_since_us_ && now.us - *calm_since_us_ >= stable_us;
}

} // namespace mikrobi::startup
