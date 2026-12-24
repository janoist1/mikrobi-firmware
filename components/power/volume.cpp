#include "mikrobi/power/volume.hpp"

namespace mikrobi::power {

void TalkButton::press(hal::MonotonicTime at) noexcept {
    down_ = true;
    turned_ = false;
    since_ = at;
    due_us_ = at.us + hold_us;
}

bool TalkButton::release(hal::MonotonicTime at) noexcept {
    const bool tap = down_ && !turned_ && at.us - since_.us < hold_us;
    down_ = false;
    return tap;
}

std::optional<std::uint8_t> TalkButton::turn(std::uint8_t volume, hal::MonotonicTime now) noexcept {
    if (!down_ || now.us < due_us_) {
        return std::nullopt;
    }
    if (!turned_) {
        turned_ = true;
        louder_ = volume <= softest || (volume < loudest && !louder_);
    }
    due_us_ = now.us + repeat_us;
    const int next = louder_ ? volume + volume_step : volume - volume_step;
    return static_cast<std::uint8_t>(std::clamp<int>(next, softest, loudest));
}

} // namespace mikrobi::power
