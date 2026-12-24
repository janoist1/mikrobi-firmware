#ifndef MIKROBI_UPDATE_JOURNAL_HPP
#define MIKROBI_UPDATE_JOURNAL_HPP

#include <array>
#include <cstdint>

#include "mikrobi/store/record_storage.hpp"

namespace mikrobi::update {

using Digest = std::array<std::uint8_t, 32>; // SHA-256.

// The file that a selection names.
struct Artifact {
    std::uint32_t size{};
    Digest digest{};
};
constexpr bool operator==(const Artifact &left, const Artifact &right) noexcept {
    if (left.size != right.size) {
        return false;
    }
    for (std::size_t i = 0; i < left.digest.size(); ++i) {
        if (left.digest[i] != right.digest[i]) {
            return false;
        }
    }
    return true;
}

enum class Phase : std::uint8_t { idle, offered, downloading, verified, selected, pending_boot };
enum class Outcome : std::uint8_t { none, confirmed, rolled_back, failed };

// One release of the server on this robot, rules R1 to R4 of services-v1.0. Only the steps, which
// touch nothing. Whoever makes a step stores the journal before its effect, apart from the mark in
// the slot, which comes before `confirmed`. A step that does not fit the phase changes nothing.
struct Journal {
    static constexpr std::uint8_t tries = 3;

    Phase phase = Phase::idle;
    Outcome outcome = Outcome::none; // Of the last concluded selection.
    std::uint8_t attempts = 0;       // Downloads that failed, for the highest selection.
    std::uint8_t slot = 0;           // Where the candidate goes.
    std::int64_t high = -1;          // The highest selection seen.
    std::int64_t last = -1;          // The last one with an outcome.
    Artifact artifact{};             // Of the highest selection.
    Digest app{};                    // How the candidate names itself, from its app description.

    // Whether the server may still ask for this one.
    bool open(std::uint32_t selection) const noexcept {
        return selection > last && selection >= high;
    }
    // One selection keeps its file.
    bool changed(std::uint32_t selection, const Artifact &file) const noexcept {
        return selection == high && !(file == artifact);
    }
    // A selection that does not suit this robot is only remembered.
    void offer(std::uint32_t selection, const Artifact &file, bool suitable) noexcept;
    void withdraw() noexcept; // Also for a replacement. Nothing comes back after `selected`.
    void download(std::uint8_t into) noexcept;
    void downloaded(const Digest &name) noexcept;
    void failed() noexcept; // Spends a try, the third one concludes.
    void paused() noexcept; // Somebody needs the robot. Costs no try.
    void select() noexcept;
    void booted() noexcept; // The candidate runs for the first time.
    void conclude(Outcome with) noexcept;
};

// The journal in its record. Without permission to keep records it stays empty.
class Ledger {
  public:
    static constexpr hal::RecordKey key{0x4D4B5500};
    static constexpr std::size_t bytes = 96;

    // `kept` says whether this firmware may write its records.
    Ledger(store::Records &records, bool kept) noexcept : records_(records), kept_(kept) {}

    // Blocks. Once, before anything else.
    void load() noexcept;
    // Blocks. False: nothing changed in the record, and it is not usable any more in this run.
    bool save() noexcept;

    bool kept() const noexcept { return kept_; }
    // False after a record that cannot be read, or written.
    bool usable() const noexcept { return kept_ && usable_; }

    Journal journal{};

  private:
    store::Records &records_;
    const bool kept_;
    bool usable_ = false;
};

// The owner allows this one robot to lose an image that is not Mikrobi. A record of its own, so
// that no journal and no setting can turn it on by accident. Anything but the exact record means
// no.
bool may_lose_foreign_image(store::Records &records) noexcept;
// Nothing calls this yet. False: not stored.
bool allow_losing_foreign_image(store::Records &records) noexcept;

} // namespace mikrobi::update

#endif
