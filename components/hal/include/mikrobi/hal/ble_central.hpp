#ifndef MIKROBI_HAL_BLE_CENTRAL_HPP
#define MIKROBI_HAL_BLE_CENTRAL_HPP

#include <array>

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct BlePeer {
    std::array<std::uint8_t, 6> address{};
    bool random_address{};
};

struct BleScanResult {
    Completion result{};
    BlePeer peer{};
    std::array<std::uint8_t, 31> advertisement{};
    std::uint8_t bytes{};
};

// 128-bit UUIDs in canonical byte order, including expanded 16-bit UUIDs.
struct BleCharacteristic {
    std::array<std::uint8_t, 16> service{};
    std::array<std::uint8_t, 16> characteristic{};
};

// Scan returns one legacy advertisement (value only); connect binds one GATT link to the
// request generation. Enable notifications before reading them. Each read, write-with-response
// or notification read uses that link and its caller-provided slot. Writes are read-only to
// the port. Successful reads fill the bytes reported on completion. Error progress is zero
// and a failed write may have reached
// the peer. Cancel stops scans and retires links through the generation. Deadlines use the
// monotonic clock. Follows AsyncPort context, ownership and cancellation. Additional
// failures: disconnected, not_found, unsupported, no_space, io_error.
//
// Disconnect uses a request generation strictly greater than through. On acceptance it
// applies cancel(through). It succeeds after teardown has released the radio resources
// held by retired work and all affected callbacks, including buffer returns, have been delivered.
// An already disconnected and drained link succeeds. An accepted fence still completes when there
// is no in-flight GATT operation.
class BleCentral : public AsyncPort {
  public:
    virtual Status scan(Request request, Receiver<BleScanResult> receiver) noexcept = 0;
    virtual Status connect(Request request, BlePeer peer,
                           Receiver<Completion> receiver) noexcept = 0;
    virtual Status read(Request request, const BleCharacteristic &attribute, Buffer output,
                        Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status write(Request request, const BleCharacteristic &attribute, Buffer input,
                         Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status set_notifications(Request request, const BleCharacteristic &attribute,
                                     bool enabled, Receiver<Completion> receiver) noexcept = 0;
    virtual Status next_notification(Request request, const BleCharacteristic &attribute,
                                     Buffer output,
                                     Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status disconnect(Request request, Generation through,
                              Receiver<Completion> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
