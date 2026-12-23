#include "startup/esp_machine.hpp"

#include "diagnostics/native_diagnostics.hpp"

#include "esp_system.h"
#include "esp_wifi.h"

namespace mikrobi::startup {

namespace {
constexpr bool same(Reset reason, esp_reset_reason_t sdk) {
    return static_cast<int>(reason) == static_cast<int>(sdk);
}
// The SDK numbers them without gaps, so the ones between these agree as well.
static_assert(same(Reset::unknown, ESP_RST_UNKNOWN) && same(Reset::power_on, ESP_RST_POWERON) &&
              same(Reset::software, ESP_RST_SW) && same(Reset::panic, ESP_RST_PANIC) &&
              same(Reset::interrupt_watchdog, ESP_RST_INT_WDT) &&
              same(Reset::task_watchdog, ESP_RST_TASK_WDT) &&
              same(Reset::other_watchdog, ESP_RST_WDT) && same(Reset::brownout, ESP_RST_BROWNOUT) &&
              same(Reset::usb, ESP_RST_USB) && same(Reset::cpu_lockup, ESP_RST_CPU_LOCKUP));
} // namespace

Reset EspMachine::reset_reason() noexcept { return static_cast<Reset>(esp_reset_reason()); }

diag::Recorder &EspMachine::start_diagnostics() noexcept {
    recorder_ = &diagnostics::start();
    return *recorder_;
}

bool EspMachine::start_robot() noexcept { return robot::start(board_, *recorder_); }

// The SDK stops Wi-Fi in a shutdown handler, which waits without a limit for a lock that the
// hanging task may hold. The reset ends the radio anyway.
void EspMachine::restart() noexcept {
    esp_unregister_shutdown_handler(reinterpret_cast<shutdown_handler_t>(esp_wifi_stop));
    esp_restart();
}

} // namespace mikrobi::startup
