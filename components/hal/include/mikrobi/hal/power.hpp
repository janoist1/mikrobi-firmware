#ifndef MIKROBI_HAL_POWER_HPP
#define MIKROBI_HAL_POWER_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

enum class PowerMode : std::uint8_t { active, idle, sleep };

struct PowerState {
    Completion result{};
    MonotonicTime observed_at{};
    std::uint16_t battery_mv{};
    bool on_external_power{};
    bool charging{};
};

// Measure supply or request an authorized power mode in the monotonic deadline domain.
// Callbacks return values only. Cancel stops pending work; an applied transition may have
// changed the current mode, so apply a new mode explicitly if needed. Waking must still
// allow terminal delivery. Follows AsyncPort context and cancellation. Additional failures:
// unsupported mode or sensor, io_error. Use measurement data only on ok.
class Power : public AsyncPort {
  public:
    virtual Status measure(Request request, Receiver<PowerState> receiver) noexcept = 0;
    virtual Status set_mode(Request request, PowerMode mode,
                            Receiver<Completion> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
