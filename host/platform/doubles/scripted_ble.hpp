#ifndef MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_BLE_HPP
#define MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_BLE_HPP

#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "../operation_queue.hpp"
#include "mikrobi/hal/ble_central.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "outcome_script.hpp"

namespace mikrobi::host {

// Lose the link around one GATT exchange (read, write or subscription change), counted from zero
// over the life of the double. Either way the central sees only `disconnected`. The peer did not
// see a request lost before its effect. It keeps the change when only the response is lost, so a
// resumed transfer has to check what arrived.
struct BleLoss {
    enum class Checkpoint : std::uint8_t { before_effect, after_effect };
    std::size_t exchange = 0;
    Checkpoint checkpoint = Checkpoint::before_effect;

    static BleLoss seeded(std::uint32_t seed, std::size_t exchanges);
};

// A central and its one scripted peer. The peer keeps attribute values across links and drops
// subscriptions and queued notifications with the link.
class ScriptedBle final : public hal::BleCentral {
  public:
    using Bytes = std::vector<std::uint8_t>;
    static constexpr std::size_t notification_capacity = 16;

    ScriptedBle(BufferPool &pool, const hal::MonotonicClock &clock, hal::BlePeer peer);

    // Scenario controls.
    OutcomeScript script; // Shared by scan, connect and GATT exchanges, in submission order.
    void advertise(const Bytes &advertisement); // At most 31 bytes, consumed by one scan.
    void set_value(const hal::BleCharacteristic &attribute, Bytes data);
    const Bytes *value(const hal::BleCharacteristic &attribute) const noexcept;
    void notify(const hal::BleCharacteristic &attribute, Bytes data); // Dropped if not enabled.
    void lose_link() noexcept;                                        // Now.
    void lose_link_at(BleLoss loss) noexcept { loss_ = loss; }

    hal::Status scan(hal::Request request,
                     hal::Receiver<hal::BleScanResult> receiver) noexcept override;
    hal::Status connect(hal::Request request, hal::BlePeer peer,
                        hal::Receiver<hal::Completion> receiver) noexcept override;
    hal::Status read(hal::Request request, const hal::BleCharacteristic &attribute,
                     hal::Buffer output,
                     hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status write(hal::Request request, const hal::BleCharacteristic &attribute,
                      hal::Buffer input,
                      hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status set_notifications(hal::Request request, const hal::BleCharacteristic &attribute,
                                  bool enabled,
                                  hal::Receiver<hal::Completion> receiver) noexcept override;
    hal::Status next_notification(hal::Request request, const hal::BleCharacteristic &attribute,
                                  hal::Buffer output,
                                  hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status disconnect(hal::Request request, hal::Generation through,
                           hal::Receiver<hal::Completion> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    struct Attribute {
        hal::BleCharacteristic id{};
        Bytes value;
        bool notifying = false;
        std::deque<Bytes> notifications;
    };
    enum class Kind : std::uint8_t { connect, read, write, subscribe, unsubscribe };
    struct Exchange : ScriptedWork {
        Kind kind{};
        hal::BleCharacteristic attribute{};
        hal::BlePeer peer{};
    };
    using Transfers = OperationQueue<hal::BufferCompletion, Exchange>;
    using Controls = OperationQueue<hal::Completion, Exchange>;

    Attribute *find(const hal::BleCharacteristic &attribute) noexcept;
    hal::Status link_status(const hal::Request &request, hal::MonotonicTime now) const noexcept;
    template <typename Queue, typename Event>
    hal::Status exchange(Queue &queue, const hal::Request &request, Exchange work,
                         hal::Buffer buffer, hal::Receiver<Event> receiver) noexcept;
    template <typename Effect> hal::Status perform(Effect effect) noexcept;
    hal::Status control(const Exchange &work) noexcept;
    hal::Status access(const Transfers::Entry &entry, hal::BufferCompletion &event) noexcept;
    void answer_scan(hal::MonotonicTime now) noexcept;
    void deliver_notification(hal::MonotonicTime now) noexcept;
    void close_link() noexcept;

    const hal::MonotonicClock &clock_;
    hal::BlePeer peer_;
    std::vector<Attribute> attributes_;
    std::deque<Bytes> advertisements_;
    std::optional<BleLoss> loss_;
    std::size_t exchanges_ = 0;

    Admission admission_;
    OperationQueue<hal::BleScanResult, ScriptedWork> scans_;
    Controls controls_;
    Transfers transfers_;
    Transfers notifications_;
    Controls fences_;
    std::uint64_t attempted_ = 0; // Generation of the latest connect.
    std::uint64_t link_ = 0;      // Generation of the open link, or zero.
};

} // namespace mikrobi::host

#endif
