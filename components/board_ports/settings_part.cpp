#include "mikrobi/ports/settings_part.hpp"

#include <algorithm>

namespace mikrobi::ports {

void SettingsPart::loaded() noexcept {
    phase_ = Phase::ready;
    if (store_.diagnostics().last_result == hal::Status::ok) {
        // Who turned the volume before this was read keeps it.
        const auto stored = std::max<int>(store_.settings().volume_percent, power::softest);
        auto expected = Shared::first_volume;
        shared_.volume.compare_exchange_strong(expected, static_cast<std::uint8_t>(stored),
                                               std::memory_order_relaxed);
    }
    seen_ = shared_.volume.load(std::memory_order_relaxed);
    due_us_ = clock_.now().us + settle_us;
}

void SettingsPart::poll() noexcept {
    if (!keep_) {
        return;
    }
    const auto now = clock_.now().us;
    if (phase_ == Phase::fresh) {
        phase_ = Phase::loading;
        store_.load({{now + limit_us}});
        return;
    }
    store_.poll();
    if (store_.busy()) {
        return;
    }
    if (phase_ == Phase::loading) {
        loaded();
    }
    const auto volume = shared_.volume.load(std::memory_order_relaxed);
    if (volume != seen_) {
        seen_ = volume;
        due_us_ = now + settle_us;
    }
    if (volume == store_.settings().volume_percent || now < due_us_ ||
        busy(shared_.expression.load(std::memory_order_relaxed))) {
        return;
    }
    due_us_ = now + again_us;
    auto proposed = store_.settings();
    proposed.volume_percent = volume;
    store_.save(proposed, {{now + limit_us}});
}

} // namespace mikrobi::ports
