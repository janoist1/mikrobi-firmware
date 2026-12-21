#ifndef MIKROBI_HAL_TYPES_HPP
#define MIKROBI_HAL_TYPES_HPP

#include <cstdint>

namespace mikrobi::hal {

enum class Status : std::uint8_t {
    ok,
    busy,
    invalid,
    unavailable,
    unsupported,
    stale,
    timed_out,
    cancelled,
    io_error,
    disconnected,
    verification_failed,
    clock_unknown,
    not_found,
    no_space,
    corrupt,
};

struct SamplePosition {
    std::uint64_t value{};
};
struct SampleDuration {
    std::uint64_t value{};
};
struct SampleRate {
    std::uint32_t hz{};
};

// One signed mono PCM16 frame occupies two bytes. An empty extent matches zero frames.
constexpr std::uint32_t pcm16_frame_bytes = 2;
constexpr bool pcm16_extent_matches(std::uint32_t bytes, SampleDuration frames) noexcept {
    return bytes % pcm16_frame_bytes == 0 && bytes / pcm16_frame_bytes == frames.value;
}

// All arithmetic leaves the output unchanged on failure. Positions are stream-local.
// Advance fails on overflow. Distance fails if end precedes start.
bool advance(SamplePosition start, SampleDuration count, SamplePosition &end) noexcept;
bool distance(SamplePosition start, SamplePosition end, SampleDuration &count) noexcept;
// A device counter may wrap. Sample it less than half a counter cycle apart and reset the
// stream on device reset. Deltas of half a cycle or more are rejected as ambiguous.
bool counter_delta(std::uint32_t before, std::uint32_t after, SampleDuration &count) noexcept;
// Round down. Fail for a zero rate or a result that cannot fit in uint64_t.
bool duration_us(SampleDuration count, SampleRate rate, std::uint64_t &microseconds) noexcept;

struct MonotonicTime {
    std::uint64_t us{};
};

struct Deadline {
    MonotonicTime at{};
    // The deadline is due at equality. All timestamps come from the same clock instance.
    constexpr bool expired(MonotonicTime now) const noexcept { return now.us >= at.us; }
};

struct Generation {
    std::uint64_t value{};
};

struct Operation {
    Generation generation{};
    std::uint64_t sequence{};
};

constexpr bool operator==(Operation left, Operation right) noexcept {
    return left.generation.value == right.generation.value && left.sequence == right.sequence;
}

struct Request {
    Operation operation{};
    Deadline deadline{};
};

// An index into a composition-provisioned pool. The pool and slot pair names one storage region.
struct BufferHandle {
    std::uint16_t pool{};
    std::uint16_t slot{};
};

constexpr bool operator==(BufferHandle left, BufferHandle right) noexcept {
    return left.pool == right.pool && left.slot == right.slot;
}

struct Buffer {
    BufferHandle handle{};
    std::uint32_t bytes{};
};

struct Completion {
    Operation operation{};
    Status status = Status::invalid;
};

struct BufferCompletion {
    Completion result{};
    BufferHandle buffer{};
    // Count of valid output bytes or the input prefix actually consumed, where the port defines
    // partial progress. The count never exceeds the byte extent submitted with the buffer.
    std::uint32_t bytes{};
};

// The event reference remains valid only for the duration of notify.
template <typename Event> struct Receiver {
    void *context = nullptr;
    void (*notify)(void *, const Event &) noexcept = nullptr;
};

// Every async port has one serialized owner context. The owner calls all methods there and
// retains receivers until terminal delivery. Other borrowed arguments are copied before return.
// Driver workers/ISRs may queue bounded events. Only poll dispatches callbacks, in owner context.
// Callbacks do bounded work, never block, and do not call back into the port. No method blocks or
// allocates on the hot path.
//
// Valid submissions have nonzero generation and sequence, a live receiver, and, for buffer
// requests, exclusive ownership of an available pool slot and an extent within that slot.
// Accepted generations advance monotonically per port. Sequences advance within a generation. Never
// wrap or reuse an operation ID during a port lifetime. Older in-flight work may still drain.
//
// Immediate failures for any submission: invalid (request or arguments), busy (capacity),
// unavailable (port disabled), stale (retired or superseded generation), timed_out (already
// due). Rejected requests retain caller ownership and emit no callback. An accepted request
// emits exactly one terminal callback, even when it fails. Buffer ownership returns at that
// callback after driver access has ceased; the port must preserve the original operation ID.
//
// Cancel retires all generations through the given value, including any with pending work.
// It is idempotent and fences new effects. A committed terminal outcome stays committed;
// otherwise pending work ends cancelled, or timed_out if already due when observed. A
// driver completion observed at/after the deadline times out. Further driver notifications
// for a terminal operation are discardable using the original ID. The owner must consume
// even a retired generation's first terminal callback to reclaim its buffer before ignoring
// obsolete application effects. Poll through drain before tearing down the port or pool.
class AsyncPort {
  public:
    virtual ~AsyncPort() = default;
    virtual void poll() noexcept = 0;
    virtual void cancel(Generation through) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
