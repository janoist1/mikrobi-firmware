#ifndef MIKROBI_HAL_CAMERA_HPP
#define MIKROBI_HAL_CAMERA_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct CameraFrame {
    BufferCompletion transfer{};
    MonotonicTime captured_at{};
    std::uint16_t width{};
    std::uint16_t height{};
    std::uint32_t stride_bytes{};
};

// One lease for one RGB565 frame in native endian. Capture into the caller's slot;
// success reports geometry and monotonic capture time. Failure reports zero bytes and
// no valid frame metadata. Cancel releases the lease when hardware is safe and returns
// the slot. Follows AsyncPort context, ownership and cancellation. Additional failures:
// unsupported (capture capability), no_space (frame exceeds extent), io_error (driver).
class Camera : public AsyncPort {
  public:
    virtual Status capture(Request request, Buffer output,
                           Receiver<CameraFrame> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
