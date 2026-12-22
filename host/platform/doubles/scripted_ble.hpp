#ifndef MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_BLE_HPP
#define MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_BLE_HPP

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "../operation_queue.hpp"
#include "fixed_queue.hpp"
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

    // Empty, so no loss, without exchanges.
    static std::optional<BleLoss> seeded(std::uint32_t seed, std::size_t exchanges);
};

// A central and its one scripted peer. The peer keeps attribute values across links and drops
// subscriptions and queued notifications with the link.
//
// Sizes follow the radio. A characteristic holds at most 512 bytes. One write or notification
// carries at most the ATT MTU minus 3 bytes, so a larger write is invalid and the core has to
// split it. A read returns the whole value, as a long read does.
//
// Scripted `disconnected` outcomes of connected operations lose the link like any other loss.
// Disabling notifications drops the queued ones and ends a waiting read as cancelled. A scan or
// notification read that completes late leaves its data for the next one.
class ScriptedBle final : public hal::BleCentral {
  public:
    using Bytes = std::vector<std::uint8_t>;
    static constexpr std::size_t value_capacity = 512;
    static constexpr std::size_t advertisement_capacity = 16;
    static constexpr std::size_t notification_capacity = 16; // Per characteristic.
    static constexpr std::uint16_t default_att_mtu = 247;

    // The MTU that every link negotiates, limited to the 23 to 517 bytes that ATT allows.
    ScriptedBle(BufferPool &pool, const hal::MonotonicClock &clock, hal::BlePeer peer,
                std::uint16_t att_mtu = default_att_mtu);

    // Scenario controls. The calls that take data return false and change nothing if the peer
    // could not do that: the data is too large, a queue is full or nobody subscribed.
    OutcomeScript script; // Shared by scan, connect and GATT exchanges, in submission order.
    [[nodiscard]] bool advertise(const Bytes &advertisement) noexcept; // Consumed by one scan.
    [[nodiscard]] bool set_value(const hal::BleCharacteristic &attribute, const Bytes &data);
    [[nodiscard]] bool notify(const hal::BleCharacteristic &attribute, const Bytes &data) noexcept;
    std::optional<Bytes> value(const hal::BleCharacteristic &attribute) const;
    std::size_t transfer_limit() const noexcept { return transfer_limit_; }
    void lose_link() noexcept; // Now.
    void lose_link_at(std::optional<BleLoss> loss) noexcept { loss_ = loss; }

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
    // Fixed storage, because poll must not allocate.
    template <std::size_t capacity> struct Data {
        std::array<std::uint8_t, capacity> bytes{};
        std::size_t size = 0;
        bool assign(const std::uint8_t *data, std::size_t count) noexcept;
    };
    using Value = Data<value_capacity>;
    using Advertisement = Data<31>;
    struct Attribute {
        hal::BleCharacteristic id{};
        Value value{};
        bool notifying = false;
        FixedQueue<Value, notification_capacity> notifications{};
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
    std::uint64_t live_generation() noexcept;
    bool occupied(std::uint64_t generation) const noexcept;
    static hal::Status copy_out(const Value &value, hal::Buffer buffer, std::uint8_t *output,
                                hal::BufferCompletion &event) noexcept;
    hal::Status link_status(const hal::Request &request, hal::MonotonicTime now) const noexcept;
    template <typename Queue, typename Event>
    hal::Status exchange(Queue &queue, const hal::Request &request, Exchange work,
                         hal::Buffer buffer, hal::Receiver<Event> receiver) noexcept;
    template <typename Effect> hal::Status perform(Effect effect) noexcept;
    hal::Status control(const Exchange &work) noexcept;
    hal::Status access(const Transfers::Entry &entry, hal::BufferCompletion &event) noexcept;
    void silence(Attribute &attribute) noexcept;
    void answer_scan() noexcept;
    void deliver_notification() noexcept;
    void close_link() noexcept;

    const hal::MonotonicClock &clock_;
    hal::BlePeer peer_;
    std::size_t transfer_limit_;
    std::vector<Attribute> attributes_;
    FixedQueue<Advertisement, advertisement_capacity> advertisements_;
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
