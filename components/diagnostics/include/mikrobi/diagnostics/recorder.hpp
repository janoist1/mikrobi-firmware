#ifndef MIKROBI_DIAGNOSTICS_RECORDER_HPP
#define MIKROBI_DIAGNOSTICS_RECORDER_HPP

#include <array>
#include <atomic>
#include <cstdint>

#include "mikrobi/diagnostics/events.hpp"
#include "mikrobi/hal/types.hpp"

namespace mikrobi::diag {

// Names one turn, or the boot, for the whole run. The owner of the turn hands it on with the work,
// so a late callback still counts for its own turn.
struct Attempt {
    std::uint32_t value{};
};

struct Entry {
    enum class Kind : std::uint8_t { begin, mark, queue_age, count, finish, endpoint };
    std::uint64_t at_us{};
    std::uint32_t attempt{};
    std::uint32_t value{};
    Kind kind{};
    std::uint8_t what{}; // Event, Origin, Count or Outcome.
};

struct Slot {
    std::atomic<std::uint32_t> turn{};
    Entry entry{};
};
// A turn makes about 25 entries. This holds two turns between two polls of the reader.
inline constexpr std::uint32_t slot_count = 64;
using Slots = std::array<Slot, slot_count>;

// Written by any task on both cores, read by one. A writer takes no lock, allocates and prints
// nothing, and never waits for the reader: without a free slot the entry is lost and counted.
// Not for interrupts. Atomic, so both the recorder and the slots live in internal RAM only.
class Recorder {
  public:
    // Without slots, as in the release profile, only the totals are kept.
    // The first position is an argument so that a test can start just before the counter wraps.
    explicit Recorder(Slots *slots, std::uint32_t first = 0) noexcept;
    Recorder(const Recorder &) = delete;
    Recorder &operator=(const Recorder &) = delete;

    // Marks the event of the origin as well.
    Attempt begin(Origin origin, hal::MonotonicTime at) noexcept;
    // Once per event and turn, not once per packet. Repeats cost slots.
    // Event::queue_sampled is refused, because it needs its age. Use queue_age().
    void mark(Attempt attempt, Event event, hal::MonotonicTime at) noexcept;
    // The server closed the capture of this turn (wire::ListenClose), or the robot did. What the
    // VAD hears later is noise. Without this call, speech with a pause in it has no end in the
    // report.
    void endpoint(Attempt attempt, hal::MonotonicTime at) noexcept;
    void queue_age(Attempt attempt, std::uint32_t age_us, hal::MonotonicTime at) noexcept;
    // Whoever detects this fault says so once, before the first turn. A counter that nobody watches
    // is reported as null, because a zero would claim that the fault did not happen.
    void watch(Count what) noexcept;
    void count(Attempt attempt, Count what, std::uint32_t amount = 1) noexcept;
    // Other tasks may still mark this attempt afterwards.
    void finish(Attempt attempt, Outcome outcome) noexcept;

    // Since the start, and wrapping. Subtract two readings as unsigned numbers.
    std::uint32_t total(Count what) const noexcept;
    bool watched(Count what) const noexcept;
    std::uint32_t lost() const noexcept { return lost_.load(std::memory_order_acquire); }

    // For the one reader. False without a complete entry.
    bool take(Entry &entry) noexcept;

  private:
    void put(const Entry &entry) noexcept;

    Slots *slots_;
    std::uint32_t head_;
    std::atomic<std::uint32_t> tail_;
    std::atomic<std::uint32_t> lost_{0};
    std::atomic<std::uint32_t> attempts_{0};
    std::atomic<std::uint32_t> watched_{0}; // One bit per counter.
    std::array<std::atomic<std::uint32_t>, count_count> totals_{};
};

} // namespace mikrobi::diag

#endif
