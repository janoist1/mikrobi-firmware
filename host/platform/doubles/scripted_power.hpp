#ifndef MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_POWER_HPP
#define MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_POWER_HPP

#include "../operation_queue.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/power.hpp"
#include "outcome_script.hpp"

namespace mikrobi::host {

struct Supply {
    std::uint16_t battery_mv = 3'900;
    bool on_external_power = false;
    bool charging = false;
};

// A supply that the scenario sets and a mode that changes when a transition succeeds.
class ScriptedPower final : public hal::Power {
  public:
    explicit ScriptedPower(const hal::MonotonicClock &clock)
        : clock_(clock), measurements_(admission_, nullptr, 1),
          transitions_(admission_, nullptr, 1) {}

    Supply supply;
    OutcomeScript script; // Shared by both operations, in submission order.
    hal::PowerMode mode() const noexcept { return mode_; }

    hal::Status measure(hal::Request request,
                        hal::Receiver<hal::PowerState> receiver) noexcept override;
    hal::Status set_mode(hal::Request request, hal::PowerMode target,
                         hal::Receiver<hal::Completion> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    struct Transition : ScriptedWork {
        hal::PowerMode mode = hal::PowerMode::active;
    };
    const hal::MonotonicClock &clock_;
    Admission admission_;
    OperationQueue<hal::PowerState, ScriptedWork> measurements_;
    OperationQueue<hal::Completion, Transition> transitions_;
    hal::PowerMode mode_ = hal::PowerMode::active;
};

} // namespace mikrobi::host

#endif
