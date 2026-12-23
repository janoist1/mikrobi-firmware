#ifndef MIKROBI_HAL_ABSENT_HPP
#define MIKROBI_HAL_ABSENT_HPP

#include "mikrobi/hal/ble_central.hpp"
#include "mikrobi/hal/camera.hpp"

namespace mikrobi::hal {

// The ports of a board without the capability. Every submission is refused with unavailable, so
// the caller keeps its buffer and gets no callback. There is never anything to poll or cancel.
class AbsentCamera final : public Camera {
  public:
    Status capture(Request, Buffer, Receiver<CameraFrame>) noexcept override {
        return Status::unavailable;
    }
    void poll() noexcept override {}
    void cancel(Generation) noexcept override {}
};

class AbsentBle final : public BleCentral {
  public:
    Status scan(Request, Receiver<BleScanResult>) noexcept override { return Status::unavailable; }
    Status connect(Request, BlePeer, Receiver<Completion>) noexcept override {
        return Status::unavailable;
    }
    Status read(Request, const BleCharacteristic &, Buffer,
                Receiver<BufferCompletion>) noexcept override {
        return Status::unavailable;
    }
    Status write(Request, const BleCharacteristic &, Buffer,
                 Receiver<BufferCompletion>) noexcept override {
        return Status::unavailable;
    }
    Status set_notifications(Request, const BleCharacteristic &, bool,
                             Receiver<Completion>) noexcept override {
        return Status::unavailable;
    }
    Status next_notification(Request, const BleCharacteristic &, Buffer,
                             Receiver<BufferCompletion>) noexcept override {
        return Status::unavailable;
    }
    Status disconnect(Request, Generation, Receiver<Completion>) noexcept override {
        return Status::unavailable;
    }
    void poll() noexcept override {}
    void cancel(Generation) noexcept override {}
};

} // namespace mikrobi::hal

#endif
