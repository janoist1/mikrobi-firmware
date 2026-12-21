#ifndef MIKROBI_STORE_STORE_HPP
#define MIKROBI_STORE_STORE_HPP

#include "mikrobi/hal/storage.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mikrobi::store {

enum class Revision : std::uint16_t { v1 = 1, v2 = 2 };

class DeviceName {
  public:
    static constexpr std::size_t capacity = 24;

    // Accept 1..24 printable ASCII bytes. Failure preserves the previous name.
    bool assign(std::string_view name) noexcept;
    std::string_view view() const noexcept { return {bytes_.data(), size_}; }

  private:
    std::array<char, capacity> bytes_{'M', 'i', 'k', 'r', 'o', 'b', 'i'};
    std::size_t size_ = 7;
};

struct Settings {
    std::uint16_t volume_percent = 50;     // 0..100
    std::uint16_t brightness_percent = 60; // 0..100
    std::uint16_t mic_gain_db = 0;         // 0..30
    std::uint16_t wake_threshold = 750;    // 0..1000, in thousandths
    DeviceName device_name{};
    std::uint16_t quiet_start_minute = 0; // v2, 0..1439, in local civil time
    std::uint16_t quiet_end_minute = 0;   // Equal endpoints disable quiet hours.
};

// Both record keys are reserved for settings in the app-owned namespace.
inline constexpr std::array<hal::RecordKey, 2> slot_keys{{{0x4D4B5300}, {0x4D4B5301}}};
inline constexpr std::uint32_t record_capacity = 64;
using RecordBuffer = std::array<std::uint8_t, record_capacity>;

// Local disk format, revision settings-v2. All multibyte integers are little endian.
// Offset  Width   Value
//      0      4   Magic, ASCII "MKST"
//      4      2   Schema revision (writers emit 1 or 2)
//      6      2   Minimum reader revision (writers use 1)
//      8      8   Commit sequence (1..UINT64_MAX). Exhaustion rejects further saves.
//     16      2   Payload length in bytes, excluding the 22-byte header
//     18      4   CRC-32/ISO-HDLC over the entire record with these four bytes zeroed
//     22      8   Volume, brightness, mic gain, wake threshold (uint16 each)
//     30    1+N   Name length N (uint8), then N name bytes without a terminator
//   31+N      4   v2 prefix extends v1: quiet start and quiet end (uint16 each)
//
// Extensions append within record_capacity when they declare compatibility with an
// earlier reader. When minimum <= reader revision, a reader validates the full envelope
// and decodes the known prefix. v1 readers and v2 readers of v1 records default quiet hours.
// To preserve unread fields, a reader refuses to save when the latest record has a newer
// schema. If minimum exceeds the reader revision, an older readable slot can supply settings.
// A malformed revision pair or CRC invalidates the envelope.

struct Diagnostics {
    std::uint32_t loads = 0;
    std::uint32_t commits = 0;
    std::uint32_t rejected_records = 0;
    hal::Status last_result = hal::Status::not_found;
};

// Preconditions: one serialized owner and one writer for these keys. Port, generation
// and buffer are dedicated to this session. The buffer must be the region named by
// the handle. The owner may cancel the generation on the port and keeps the buffer,
// port and this object's address alive through drain, including after cancellation.
// Issue load before save. The deadline covers the entire operation, including both reads.
// An I/O or submission failure during load preserves the snapshot and disables save until
// a complete scan. A read completion of no_space denotes a record larger than the slot buffer.
//
// Invariant: readers select the newest valid readable slot, with A first on a tie.
// An update uses only the other slot (A for the first commit). HAL atomic publication
// is the commit point. A reader gets the last or previous committed record, never a mix.
// A failed commit leaves the prior record readable and the in-memory snapshot intact.
// Record sequences strictly increase from the latest surviving valid record, without wrap.
// The HAL buffer stays loaned through its terminal callback. No new operation starts while
// a load or save is active.
//
// Postconditions: a complete scan installs one whole snapshot or the defaults when
// neither slot contains readable settings. A completed save installs the proposed snapshot
// only after HAL success. Until then settings() returns the prior snapshot.
class Store {
  public:
    Store(hal::Storage &port, hal::Generation generation, hal::BufferHandle handle,
          RecordBuffer &buffer, Revision reader = Revision::v2) noexcept;
    Store(const Store &) = delete;
    Store &operator=(const Store &) = delete;

    hal::Status load(hal::Deadline deadline) noexcept;
    hal::Status save(const Settings &proposed, hal::Deadline deadline) noexcept;
    void poll() noexcept;
    bool busy() const noexcept { return phase_ != Phase::idle; }
    // The view reflects the next completed operation. Copy it for a stable snapshot.
    const Settings &settings() const noexcept { return current_.settings; }
    Diagnostics diagnostics() const noexcept { return diagnostics_; }

  private:
    enum class Phase : std::uint8_t { idle, read_a, next_read, read_b, write };
    struct Snapshot {
        Settings settings{};
        std::uint64_t sequence = 0;
        std::size_t slot = 0;
    };

    static void complete(void *context, const hal::BufferCompletion &event) noexcept;
    void complete_read(const hal::BufferCompletion &event) noexcept;
    hal::Status submit(std::size_t slot, std::uint32_t bytes) noexcept;
    hal::Status finish(hal::Status result) noexcept;

    hal::Storage &port_;
    RecordBuffer &buffer_;
    const hal::Generation generation_;
    const hal::BufferHandle handle_;
    const Revision reader_;
    Phase phase_ = Phase::idle;
    hal::Deadline deadline_{};
    std::uint64_t operation_sequence_ = 0;
    Snapshot current_{};
    Snapshot pending_{};
    std::uint64_t newer_schema_sequence_ = 0;
    bool saw_invalid_ = false;
    bool ready_ = false;
    bool read_only_ = false;
    Diagnostics diagnostics_{};
};

} // namespace mikrobi::store

#endif
