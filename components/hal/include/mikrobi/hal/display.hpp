#ifndef MIKROBI_HAL_DISPLAY_HPP
#define MIKROBI_HAL_DISPLAY_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct DisplayStrip {
    Buffer pixels{};
    std::uint16_t x{};
    std::uint16_t y{};
    std::uint16_t width{};
    std::uint16_t height{};
    std::uint32_t stride_bytes{};
};

// Present an RGB565 strip (native endian) in submission order on the monotonic deadline
// clock. Return the read-only slot once the device has stopped reading it. Success covers
// the whole strip. Any other outcome reports zero bytes and the strip may need a full redraw.
// Cancel drops pending strips. Follows AsyncPort context, ownership and cancellation.
// Additional failures: unsupported format capability or io_error (panel/transfer failure).
class Display : public AsyncPort {
  public:
    virtual Status present(Request request, DisplayStrip strip,
                           Receiver<BufferCompletion> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
