#include "mikrobi/update/trial.hpp"

namespace mikrobi::update {

const char *missing(const Parts &parts) noexcept {
    const struct {
        bool works;
        const char *name;
    } all[] = {{parts.settings, "settings"}, {parts.screen, "screen"},
               {parts.sound, "sound"},       {parts.button, "button"},
               {parts.wake, "wake"},         {parts.wifi_driver, "wifi_driver"},
               {parts.tasks, "tasks"},       {parts.memory, "memory"}};
    for (const auto &part : all) {
        if (!part.works) {
            return part.name;
        }
    }
    return nullptr;
}

Health Trial::poll(const Parts &parts, hal::MonotonicTime now) noexcept {
    if (!open_) {
        return Health::not_asked;
    }
    if (now.us - began_.us > health_us) {
        open_ = false;
        return Health::overdue;
    }
    if (missing(parts) != nullptr) {
        calm_since_us_.reset();
    } else if (!calm_since_us_ || parts.faults != faults_) {
        calm_since_us_ = now.us;
    }
    faults_ = parts.faults;
    if (calm_since_us_ && now.us - *calm_since_us_ >= calm_us) {
        open_ = false;
        return Health::proven;
    }
    return Health::waiting;
}

bool confirm(Slots &slots, Ledger &ledger) noexcept {
    if (slots.confirm_running() != hal::Status::ok) {
        return false;
    }
    // If this record is lost, the next start writes it.
    ledger.journal.conclude(Outcome::confirmed);
    static_cast<void>(ledger.save());
    return true;
}

void give_up(Slots &slots, Ledger &ledger) noexcept {
    ledger.journal.conclude(Outcome::rolled_back);
    static_cast<void>(ledger.save());
    // Without a way back the image stays on trial, and the bootloader ends that at the restart.
    static_cast<void>(slots.reject_running());
}

} // namespace mikrobi::update
