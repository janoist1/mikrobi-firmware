#ifndef MIKROBI_MAIN_ESP_MACHINE_HPP
#define MIKROBI_MAIN_ESP_MACHINE_HPP

#include "mikrobi/startup/startup.hpp"
#include "robot.hpp"

namespace mikrobi::startup {

// The chip and the tasks of the robot, for the main task.
class EspMachine final : public Machine {
  public:
    explicit EspMachine(const robot::Board &board) noexcept : board_(board) {}

    Reset reset_reason() noexcept override;
    diag::Recorder &start_diagnostics() noexcept override;
    bool start_robot() noexcept override;
    bool stop_robot() noexcept override { return robot::stop(); }
    // Only after `start_robot` was true. Never waits.
    Vitals vitals() noexcept override {
        const auto now = robot::vitals();
        return {now.audio, now.faults, now.ready};
    }
    void restart() noexcept override;

  private:
    const robot::Board board_;
    diag::Recorder *recorder_ = nullptr;
};

} // namespace mikrobi::startup

#endif
