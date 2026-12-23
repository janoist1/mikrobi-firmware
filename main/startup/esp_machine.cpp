#include "startup/esp_machine.hpp"

#include "diagnostics/native_diagnostics.hpp"

#include "esp_log.h"
#include "esp_system.h"

namespace mikrobi::startup {

// A trial that nobody confirmed returns to the old release at any reset. So after one of these, the
// bootloader did not do that. The flash tool starts the app with the RTC watchdog, which is
// ESP_RST_WDT, and the USB port has a reason of its own. Both are an ordinary start.
bool EspMachine::failed_before() noexcept {
    const auto reason = esp_reset_reason();
    switch (reason) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_BROWNOUT:
    case ESP_RST_CPU_LOCKUP:
    case ESP_RST_SW: // Only `restart` does that here.
        ESP_LOGE("startup", "held after reset reason %u", static_cast<unsigned>(reason));
        return true;
    default:
        return false;
    }
}

diag::Recorder &EspMachine::start_diagnostics() noexcept {
    recorder_ = &diagnostics::start();
    return *recorder_;
}

bool EspMachine::start_robot() noexcept { return robot::start(board_, *recorder_); }

void EspMachine::restart() noexcept { esp_restart(); }

} // namespace mikrobi::startup
