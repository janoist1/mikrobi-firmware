#ifndef MIKROBI_STARTUP_STARTUP_HPP
#define MIKROBI_STARTUP_STARTUP_HPP

#include <atomic>
#include <cstdint>

#include "mikrobi/board/bring_up.hpp"
#include "mikrobi/diagnostics/recorder.hpp"
#include "mikrobi/ports/board_clock.hpp"
#include "mikrobi/ports/panel_display.hpp"
#include "mikrobi/startup/health.hpp"
#include "mikrobi/ui/boot.hpp"

namespace mikrobi::startup {

// Why the chip started. The values are those of esp_reset_reason_t.
enum class Reset : std::uint8_t {
    unknown,
    power_on,
    external,
    software,
    panic,
    interrupt_watchdog,
    task_watchdog,
    other_watchdog,
    deep_sleep,
    brownout,
    sdio,
    usb,
    jtag,
    efuse,
    power_glitch,
    cpu_lockup,
};
// Whether this image ended the previous run by itself. A trial that nobody confirmed returns to the
// old release at any reset, so after one of these the bootloader did not do that.
// Not all of them can be told: the flash tool starts the app with the RTC watchdog, so that one is
// an ordinary start, and a supply that collapses can look like power_on.
bool failed(Reset reason) noexcept;

// What the start needs from the chip and from the tasks of the robot. It holds no order and no
// decision.
class Machine {
  public:
    virtual ~Machine() = default;

    virtual Reset reset_reason() noexcept = 0;
    // Asked only after a reset that `failed` names. True: another image ended the previous run, and
    // the bootloader has just returned to this one. See update::judge.
    virtual bool another_image_failed() noexcept { return false; }
    // Once. The recorder lives as long as the program.
    virtual diag::Recorder &start_diagnostics() noexcept = 0;
    // Takes the memory, then starts the tasks. The radio starts in here and nowhere else.
    // False: nothing runs.
    virtual bool start_robot() noexcept = 0;
    // True: all tasks have ended. The radio has left the network, but it is still on.
    // False: a part still runs.
    virtual bool stop_robot() noexcept = 0;
    // Asked only while the robot runs. Must not wait.
    virtual Vitals vitals() noexcept = 0;
    // Must not wait for any task, because one of them hangs. Does not return on the chip.
    virtual void restart() noexcept = 0;
};

enum class State : std::uint8_t {
    fresh,      // Before `run`.
    running,    // The robot has the board.
    held,       // The previous run failed. Dark, and nothing was started.
    dark,       // The start failed. Rail and backlight are off, no radio.
    error_face, // The board is up and shows the failure, but the robot did not start. No radio.
    stopped,    // As asked. Rail and backlight are off. The radio is on without a network, if the
                // robot ran: the stop of link::Link starts it again.
    restarting, // The robot did not stop. Rail and backlight are off, and the chip restarts.
};

// Board with visible eyes, diagnostics, robot. One attempt per boot: no failure is repeated in
// here, and most crashes hold the next start, see `failed`. For one task, apart from
// `request_stop`. In internal RAM, because it has an atomic. Nothing here writes to flash, and
// nothing touches the USB port.
class Startup {
  public:
    Startup(board::Driver &driver, board::BringUp &bring_up, board::Panel &panel,
            ui::StripPool &strips, Machine &machine) noexcept
        : driver_(driver), bring_up_(bring_up), strips_(strips), machine_(machine), clock_(driver),
          display_(panel, clock_, strips),
          face_(display_, clock_, {panel.shape().width(), panel.shape().height()},
                ports::PanelDisplay::pool_id, strips) {}
    Startup(const Startup &) = delete;
    Startup &operator=(const Startup &) = delete;

    // Once. Blocks for less than a second, unless BringUp::start never returns.
    State run(board::Painter first_picture) noexcept;
    // Every 100 ms or so after `run`. False: there is nothing left to do.
    bool poll() noexcept;
    // From any task and at any time. A step that runs already ends first.
    void request_stop() noexcept { stop_.store(true, std::memory_order_relaxed); }

    State state() const noexcept { return state_; }
    bool healthy() const noexcept { return healthy_; }
    Reset reset() const noexcept { return reset_; }
    // The step of the board that failed, for the log.
    board::Outcome board() const noexcept { return board_; }

  private:
    State start(board::Painter first_picture) noexcept;
    State stop() noexcept;
    bool show_failure() noexcept;
    void outputs_off() noexcept;
    void put_away() noexcept;
    void finish(diag::Outcome outcome) noexcept;

    board::Driver &driver_;
    board::BringUp &bring_up_;
    ui::StripPool &strips_;
    Machine &machine_;
    const ports::BoardClock clock_;
    ports::PanelDisplay display_; // Only while the robot does not have the panel.
    ui::BootDisplay face_;

    std::atomic<bool> stop_{false};
    State state_ = State::fresh;
    Reset reset_{};
    board::Outcome board_{};
    diag::Recorder *recorder_ = nullptr;
    diag::Attempt boot_{};
    Health health_{};
    bool healthy_ = false;
    bool ready_ = false;    // Marked.
    bool finished_ = false; // The boot, in the report.
};

} // namespace mikrobi::startup

#endif
