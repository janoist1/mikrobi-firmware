#include "native_diagnostics.hpp"

#include <sdkconfig.h>

// Only profiles/base/diagnostic.defaults sets this. The console needs the numbers behind it, and a
// test keeps the option out of the release profile.
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS

#include <driver/usb_serial_jtag.h>
#include <esp_heap_caps.h>
#include <esp_ipc.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

#include <algorithm>
#include <new>

#include "mikrobi/diagnostics/command.hpp"
#include "mikrobi/diagnostics/report.hpp"

namespace mikrobi::diagnostics {

namespace {

constexpr auto poll_ticks = pdMS_TO_TICKS(50);
constexpr std::size_t most_tasks = 40;

diag::Slots slots;
diag::Recorder recorder{&slots};

// What only the console task touches. It has no atomics and lives in PSRAM.
struct Workspace {
    diag::Journal journal;
    std::array<TaskStatus_t, most_tasks> states;
    std::array<diag::Task, most_tasks> tasks;
};

class Console {
  public:
    explicit Console(Workspace &workspace) noexcept : workspace_(workspace) {}

    [[noreturn]] void run() noexcept {
        for (;;) {
            char character = 0;
            const auto read = usb_serial_jtag_read_bytes(&character, 1, poll_ticks);
            workspace_.journal.poll(recorder);
            if (read == 1) {
                if (const auto command = line_.push(character)) {
                    broken_ = false;
                    execute(*command);
                }
            }
        }
    }

  private:
    // Without a listening host the first piece times out and the rest is dropped at once.
    static void write(void *self, std::string_view text) noexcept {
        auto &console = *static_cast<Console *>(self);
        console.broken_ = console.broken_ || usb_serial_jtag_write_bytes(text.data(), text.size(),
                                                                         pdMS_TO_TICKS(100)) == 0;
    }

    void execute(diag::Command command) noexcept {
        const diag::Output output{this, write};
        switch (command) {
        case diag::Command::unknown:
            write(this, "commands: turns clear totals mem window cpu stack\n");
            break;
        case diag::Command::turns:
            diag::report(output, workspace_.journal, recorder.lost());
            break;
        case diag::Command::clear:
            workspace_.journal.clear();
            break;
        case diag::Command::totals:
            diag::report(output, recorder);
            break;
        case diag::Command::mem:
            diag::report(output, heap());
            break;
        case diag::Command::window:
            window(output);
            break;
        case diag::Command::cpu:
            cpu(output);
            break;
        case diag::Command::stack:
            stack(output);
            break;
        }
    }

    static diag::Memory memory(std::uint32_t caps) noexcept {
        return {heap_caps_get_free_size(caps), heap_caps_get_minimum_free_size(caps),
                heap_caps_get_largest_free_block(caps)};
    }

    diag::Heap heap() const noexcept {
        diag::Heap now{memory(MALLOC_CAP_INTERNAL), memory(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                       memory(MALLOC_CAP_SPIRAM)};
        // During a window the SDK reports the minimum of the window only.
        now.internal.minimum = std::min(now.internal.minimum, minimum_before_window_);
        return now;
    }

    // The first call starts the window and the second one reports it. In between, the robot is idle
    // or under load. The minimum since the boot would show the start of the radio instead.
    void window(const diag::Output &output) noexcept {
        if (minimum_before_window_ == UINT32_MAX) {
            minimum_before_window_ = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
            heap_caps_monitor_local_minimum_free_size_start();
            write(this, "window: started\n");
            return;
        }
        minimum_before_window_ = UINT32_MAX; // heap() then reads the window alone.
        diag::report_window(output, heap());
        heap_caps_monitor_local_minimum_free_size_stop();
    }

    // The counter of an idle task stands still until the task is switched out. A call on its own
    // core does that.
    static void read_idle(void *idle_us) {
        const auto core = xPortGetCoreID();
        static_cast<std::uint32_t *>(idle_us)[core] = ulTaskGetIdleRunTimeCounterForCore(core);
    }

    static void snapshot(const diag::Output &output) noexcept {
        diag::Cpu now;
        now.wall_us = static_cast<std::uint64_t>(esp_timer_get_time());
        for (std::uint32_t core = 0; core < now.idle_us.size(); ++core) {
            esp_ipc_call_blocking(core, read_idle, now.idle_us.data());
        }
        diag::report(output, now);
    }

    // Two snapshots one second apart, as tools/trace expects them.
    void cpu(const diag::Output &output) noexcept {
        snapshot(output);
        const auto start = xTaskGetTickCount();
        while (xTaskGetTickCount() - start < pdMS_TO_TICKS(1000)) {
            vTaskDelay(poll_ticks);
            workspace_.journal.poll(recorder);
        }
        snapshot(output);
    }

    // The kernel scans all stacks with interrupts off on this core. Not during a measurement of
    // audio gaps.
    void stack(const diag::Output &output) noexcept {
        auto &[journal, states, tasks] = workspace_;
        const auto size = uxTaskGetSystemState(states.data(), states.size(), nullptr);
        for (std::size_t i = 0; i < size; ++i) {
            tasks[i] = {states[i].xTaskNumber, states[i].uxCurrentPriority,
                        states[i].usStackHighWaterMark * sizeof(StackType_t)};
        }
        diag::report(output, tasks.data(), size);
    }

    Workspace &workspace_;
    diag::CommandLine line_;
    std::uint32_t minimum_before_window_ = UINT32_MAX; // The largest number outside a window.
    bool broken_{};
};

void run_console(void *workspace) { Console{*static_cast<Workspace *>(workspace)}.run(); }

StackType_t console_stack[4096];
StaticTask_t console_task;

} // namespace

diag::Recorder &start() noexcept {
    auto *const place = heap_caps_malloc(sizeof(Workspace), MALLOC_CAP_SPIRAM);
    usb_serial_jtag_driver_config_t config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    if (place == nullptr || usb_serial_jtag_driver_install(&config) != ESP_OK) {
        heap_caps_free(place);
        ESP_LOGE("diagnostics", "no console"); // The robot runs without it. The recorder fills up.
        return recorder;
    }
    xTaskCreateStaticPinnedToCore(run_console, "diagnostics", sizeof(console_stack),
                                  new (place) Workspace{}, tskIDLE_PRIORITY + 1, console_stack,
                                  &console_task, 0);
    return recorder;
}

} // namespace mikrobi::diagnostics

#else

namespace mikrobi::diagnostics {

diag::Recorder &start() noexcept {
    static diag::Recorder totals{nullptr};
    return totals;
}

} // namespace mikrobi::diagnostics

#endif
