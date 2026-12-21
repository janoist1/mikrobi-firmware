#ifndef MIKROBI_HAL_AUDIO_CAPTURE_HPP
#define MIKROBI_HAL_AUDIO_CAPTURE_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct CapturedAudio {
    BufferCompletion transfer{};
    SamplePosition first{};
    SampleDuration frames{};
};

// Capture fills a pool slot with signed mono PCM16 (native endian). Reject empty or odd
// output byte extents as invalid. The stream sample clock starts at zero in each generation
// and advances past lost frames. Success reports the first
// captured sample and nonzero frame count at the requested rate. The callback reports
// transfer.bytes equal to frames * 2, at most the submitted extent. Deliver terminal
// callbacks in submission order. Failures report zero bytes and frames. Cancel retires queued
// capture and stops access to buffers before returning them. Follows AsyncPort context, ownership
// and cancellation. Additional failures: unsupported rate, io_error (including overrun when a
// complete span cannot be delivered).
class AudioCapture : public AsyncPort {
  public:
    virtual Status capture(Request request, Buffer output, SampleRate rate,
                           Receiver<CapturedAudio> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
