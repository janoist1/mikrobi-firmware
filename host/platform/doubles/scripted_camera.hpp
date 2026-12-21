#ifndef MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_CAMERA_HPP
#define MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_CAMERA_HPP

#include "../operation_queue.hpp"
#include "mikrobi/hal/camera.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "outcome_script.hpp"

namespace mikrobi::host {

struct CameraGeometry {
    std::uint16_t width = 32;
    std::uint16_t height = 24;
};

// Synthetic RGB565 frames. Each pixel depends only on the seed, the count of earlier successful
// captures and the position. One capture holds the only lease. A denied lease is an immediate
// `busy`: the caller keeps its buffer and gets no callback. A geometry without pixels has no
// capture capability and is `unsupported`.
class ScriptedCamera final : public hal::Camera {
  public:
    ScriptedCamera(BufferPool &pool, const hal::MonotonicClock &clock, CameraGeometry geometry,
                   std::uint32_t seed)
        : clock_(clock), geometry_(geometry), seed_(seed), captures_(admission_, &pool, 1) {}

    // Refuse the lease to the next otherwise acceptable captures.
    void deny_leases(std::uint32_t count) noexcept { denials_ = count; }
    OutcomeScript script;

    static std::uint16_t pixel(std::uint32_t seed, std::uint32_t frame, std::uint16_t x,
                               std::uint16_t y) noexcept;

    hal::Status capture(hal::Request request, hal::Buffer output,
                        hal::Receiver<hal::CameraFrame> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    std::uint32_t stride_bytes() const noexcept { return std::uint32_t{geometry_.width} * 2; }
    // The product of the largest dimensions does not fit in 32 bits.
    std::uint64_t frame_bytes() const noexcept {
        return std::uint64_t{stride_bytes()} * geometry_.height;
    }
    void render(std::uint8_t *output) const noexcept;

    const hal::MonotonicClock &clock_;
    CameraGeometry geometry_;
    std::uint32_t seed_;
    std::uint32_t frame_ = 0;
    std::uint32_t denials_ = 0;
    Admission admission_;
    OperationQueue<hal::CameraFrame, ScriptedWork> captures_;
};

} // namespace mikrobi::host

#endif
