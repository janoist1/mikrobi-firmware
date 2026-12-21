#ifndef MIKROBI_HAL_WAKE_INFERENCE_HPP
#define MIKROBI_HAL_WAKE_INFERENCE_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

enum class WakeDetector : std::uint8_t { none, model_a, model_b };

struct WakeResult {
    BufferCompletion transfer{};
    WakeDetector detector = WakeDetector::none;
    SamplePosition through{};
};

// Feed consecutive signed mono PCM16 blocks (native endian) at the model rate in a
// generation-local sample clock. An empty or odd pcm.bytes, or a block whose end overflows
// the sample position, is invalid. On success transfer.bytes equals pcm.bytes. Process in order and
// return the read-only slot before reporting a decision. On success, through is the exclusive end
// of the block. The detector is none on a miss. A hit identifies model_a or model_b, matching the
// corresponding wake_event source. A failed block reports none and zero bytes and invalidates the
// history. Cancel resets history through the generation. Deadlines are monotonic. Follows AsyncPort
// context, ownership and cancellation. Additional failures: unsupported rate/model, io_error.
class WakeInference : public AsyncPort {
  public:
    virtual Status infer(Request request, Buffer pcm, SamplePosition first, SampleRate rate,
                         Receiver<WakeResult> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
