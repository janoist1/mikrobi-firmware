#include "mikrobi/update/journal.hpp"

#include <algorithm>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::update {

void Journal::offer(std::uint32_t selection, const Artifact &file, bool suitable) noexcept {
    if (phase != Phase::idle || !open(selection) || changed(selection, file)) {
        return;
    }
    if (selection > high) {
        high = selection;
        artifact = file;
        attempts = 0;
    }
    if (suitable) {
        phase = Phase::offered;
    }
}

void Journal::withdraw() noexcept {
    if (phase < Phase::selected) {
        phase = Phase::idle;
    }
}

void Journal::download(std::uint8_t into) noexcept {
    if (phase == Phase::offered) {
        phase = Phase::downloading;
        slot = into;
    }
}

void Journal::downloaded(const Digest &name) noexcept {
    if (phase == Phase::downloading) {
        phase = Phase::verified;
        app = name;
    }
}

void Journal::failed() noexcept {
    // A verified image can still turn out damaged when it is read again.
    if (phase != Phase::downloading && phase != Phase::verified) {
        return;
    }
    phase = Phase::offered;
    if (++attempts >= tries) {
        conclude(Outcome::failed);
    }
}

void Journal::paused() noexcept {
    if (phase == Phase::downloading) {
        phase = Phase::offered;
    }
}

void Journal::select() noexcept {
    if (phase == Phase::verified) {
        phase = Phase::selected;
    }
}

void Journal::booted() noexcept {
    if (phase == Phase::selected) {
        phase = Phase::pending_boot;
    }
}

void Journal::conclude(Outcome with) noexcept {
    if (phase != Phase::idle) {
        phase = Phase::idle;
        outcome = with;
        last = high;
    }
}

namespace {
// Little endian: magic, phase, outcome, attempts, slot, high + 1, last + 1, size, digest, app. The
// last four bytes are zero. NVS has its own checksum for each entry.
constexpr std::array<std::uint8_t, 4> magic{'M', 'K', 'U', '1'};
constexpr std::size_t numbers = 8, file = 24, name = 60;
static_assert(name + sizeof(Digest) + 4 == Ledger::bytes);
using Record = std::array<std::uint8_t, Ledger::bytes>;

void put(std::uint8_t *out, std::uint64_t value, std::size_t width) noexcept {
    for (std::size_t i = 0; i < width; ++i) {
        out[i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
}
std::uint64_t get(const std::uint8_t *in, std::size_t width) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i) {
        value |= std::uint64_t{in[i]} << (8 * i);
    }
    return value;
}

Record encode(const Journal &journal) noexcept {
    Record out{};
    std::copy(magic.begin(), magic.end(), out.begin());
    out[4] = static_cast<std::uint8_t>(journal.phase);
    out[5] = static_cast<std::uint8_t>(journal.outcome);
    out[6] = journal.attempts;
    out[7] = journal.slot;
    put(&out[numbers], static_cast<std::uint64_t>(journal.high + 1), 8);
    put(&out[numbers + 8], static_cast<std::uint64_t>(journal.last + 1), 8);
    put(&out[file], journal.artifact.size, 4);
    std::copy(journal.artifact.digest.begin(), journal.artifact.digest.end(), &out[file + 4]);
    std::copy(journal.app.begin(), journal.app.end(), &out[name]);
    return out;
}

bool decode(const Record &in, Journal &out) noexcept {
    constexpr std::uint64_t most = std::uint64_t{UINT32_MAX} + 1;
    const auto high = get(&in[numbers], 8), last = get(&in[numbers + 8], 8);
    if (!std::equal(magic.begin(), magic.end(), in.begin()) ||
        in[4] > static_cast<std::uint8_t>(Phase::pending_boot) ||
        in[5] > static_cast<std::uint8_t>(Outcome::failed) || in[6] > Journal::tries || in[7] > 1 ||
        high > most || last > high) {
        return false;
    }
    out.phase = static_cast<Phase>(in[4]);
    out.outcome = static_cast<Outcome>(in[5]);
    out.attempts = in[6];
    out.slot = in[7];
    out.high = static_cast<std::int64_t>(high) - 1;
    out.last = static_cast<std::int64_t>(last) - 1;
    out.artifact.size = static_cast<std::uint32_t>(get(&in[file], 4));
    std::copy_n(&in[file + 4], out.artifact.digest.size(), out.artifact.digest.begin());
    std::copy_n(&in[name], out.app.size(), out.app.begin());
    return out.phase == Phase::idle || high > last;
}

constexpr hal::RecordKey permission_key{0x4D4B5501};
constexpr std::array<std::uint8_t, 8> permission{'M', 'K', 'L', 'O', 'S', 'E', '0', '1'};
} // namespace

void Ledger::load() noexcept {
    journal = {};
    usable_ = false;
    if (!kept_) {
        return;
    }
    Record record{};
    std::size_t size = 0;
    const auto status = records_.read(key, record.data(), record.size(), size);
    usable_ = status == hal::Status::not_found ||
              (status == hal::Status::ok && size == record.size() && decode(record, journal));
}

bool Ledger::save() noexcept {
    if (!usable()) {
        return false;
    }
    const auto record = encode(journal);
    usable_ = records_.write(key, record.data(), record.size()) == hal::Status::ok;
    return usable_;
}

bool may_lose_foreign_image(store::Records &records) noexcept {
    std::array<std::uint8_t, permission.size()> found{};
    std::size_t size = 0;
    return records.read(permission_key, found.data(), found.size(), size) == hal::Status::ok &&
           size == found.size() && found == permission;
}

bool allow_losing_foreign_image(store::Records &records) noexcept {
    return records.write(permission_key, permission.data(), permission.size()) == hal::Status::ok;
}

} // namespace mikrobi::update
