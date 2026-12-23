#ifndef MIKROBI_DIAGNOSTICS_JOURNAL_HPP
#define MIKROBI_DIAGNOSTICS_JOURNAL_HPP

#include <array>
#include <cstdint>
#include <optional>

#include "mikrobi/diagnostics/recorder.hpp"

namespace mikrobi::diag {

// One attempt, put together from its entries in any order.
struct Turn {
    std::uint32_t attempt{};
    Origin origin{};
    std::optional<Outcome> outcome{}; // Empty until the turn is finished.
    // An entry was lost while the turn was open. It may be one of this turn, so an absent mark does
    // not mean that nothing happened, and the counts are too low.
    bool incomplete{};
    std::uint32_t queue_age_us{};
    std::array<std::optional<std::uint32_t>, count_count> counts{}; // Empty when not watched.

    std::optional<std::uint64_t> at_us(Event event) const noexcept;

  private:
    friend class Journal;
    void mark(std::size_t event, std::uint64_t time) noexcept;

    std::uint32_t lost_before_{};
    std::uint64_t speech_us_{};                   // Last start of speech, plus one.
    std::array<std::uint64_t, event_count> at_{}; // Plus one, so that zero means absent.
};

// The turns of one conversation, for the task that reports them. It has no atomics and may live in
// PSRAM. When it is full, further turns are counted and the first ones are kept.
class Journal {
  public:
    static constexpr std::size_t capacity = 16;

    // Often enough that the recorder never fills up. Takes at most its slot count per call.
    void poll(Recorder &recorder) noexcept;
    // Forgets what was reported. A last turn that is still open stays.
    void clear() noexcept;

    std::size_t size() const noexcept { return size_; }
    const Turn &operator[](std::size_t index) const noexcept { return turns_[index]; }
    std::uint32_t turns_lost() const noexcept { return turns_lost_; }
    // Entries of a turn that is not here: lost, cleared or never begun.
    std::uint32_t unmatched() const noexcept { return unmatched_; }

  private:
    void apply(const Entry &entry, const Recorder &recorder) noexcept;

    std::array<Turn, capacity> turns_{};
    std::size_t size_{};
    std::uint32_t turns_lost_{};
    std::uint32_t unmatched_{};
};

} // namespace mikrobi::diag

#endif
