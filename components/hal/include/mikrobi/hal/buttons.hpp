#ifndef MIKROBI_HAL_BUTTONS_HPP
#define MIKROBI_HAL_BUTTONS_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

enum class Button : std::uint8_t { primary, volume_up, volume_down };
enum class ButtonEdge : std::uint8_t { pressed, released };

struct ButtonEvent {
    Completion result{};
    MonotonicTime observed_at{};
    Button button{};
    ButtonEdge edge{};
};

// Read the next debounced edge after acceptance. At most one read is admitted. Timestamp
// uses the local monotonic clock. Events are values without loaned buffers. Cancel drops
// the pending read and its buffered edges. Follows AsyncPort context and callback rules.
// Additional failure: io_error (input failure or edge overrun). Read event data only on ok.
class Buttons : public AsyncPort {
  public:
    virtual Status next(Request request, Receiver<ButtonEvent> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
