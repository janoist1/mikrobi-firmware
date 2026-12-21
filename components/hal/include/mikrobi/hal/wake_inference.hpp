#ifndef MIKROBI_HAL_WAKE_INFERENCE_HPP
#define MIKROBI_HAL_WAKE_INFERENCE_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct WakeResult {
    BufferCompletion transfer{};
    bool detected{};
    SamplePosition through{};
};

// Feed consecutive signed mono PCM16 blocks (native endian) at the model rate in a
// generation-local sample clock. Process in order and return the read-only slot before
// reporting a decision. A successful decision refers to the exclusive end of the block.
// A failed block reports zero bytes and invalidates the inference history. Cancel resets
// history through the generation. Deadlines are monotonic. Follows AsyncPort context,
// ownership and cancellation. Additional failures: unsupported rate/model, io_error.
class WakeInference : public AsyncPort {
  public:
    virtual Status infer(Request request, Buffer pcm, SamplePosition first, SampleRate rate,
                         Receiver<WakeResult> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
