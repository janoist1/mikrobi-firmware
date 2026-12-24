#ifndef MIKROBI_TESTS_FW009_FAKE_SLOTS_HPP
#define MIKROBI_TESTS_FW009_FAKE_SLOTS_HPP

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "mikrobi/update/boot.hpp"
#include "mikrobi/update/slots.hpp"

namespace mikrobi::test {

using hal::Status;
using update::SlotState;

// One supply for everything that keeps something. It can end before any change of the flash, and
// then nothing changes any more until the next start.
struct Supply {
    int changes = 0;
    int ends_before = -1;
    bool out = false;
    bool change() {
        out = out || changes == ends_before;
        changes += out ? 0 : 1;
        return !out;
    }
};

struct PoweredRecords final : store::Records {
    explicit PoweredRecords(Supply &power) : supply(power) {}
    Status read(hal::RecordKey key, std::uint8_t *output, std::size_t capacity,
                std::size_t &size) noexcept override {
        const auto found = kept.find(key.value);
        if (broken || found == kept.end()) {
            return broken ? Status::io_error : Status::not_found;
        }
        if (found->second.size() > capacity) {
            return Status::no_space;
        }
        std::copy(found->second.begin(), found->second.end(), output);
        size = found->second.size();
        return Status::ok;
    }
    Status write(hal::RecordKey key, const std::uint8_t *input,
                 std::size_t size) noexcept override {
        ++writes;
        if (full || !supply.change()) {
            return Status::no_space;
        }
        kept[key.value].assign(input, input + size);
        return Status::ok;
    }
    Supply &supply;
    std::map<std::uint32_t, std::vector<std::uint8_t>> kept;
    bool full = false, broken = false;
    int writes = 0;
};

// An app as the SDK lays it out, as far as anybody here looks at it. The last byte makes the sum
// zero, in place of the checksum and hash of a real one.
inline std::vector<std::uint8_t> make_image(const std::string &project, std::size_t size,
                                            std::uint8_t seed, std::uint8_t chip = 9) {
    std::vector<std::uint8_t> image(size);
    for (std::size_t i = 0; i < size; ++i) {
        image[i] = static_cast<std::uint8_t>(i * 7 + seed);
    }
    std::fill_n(image.begin(), 32 + 256, std::uint8_t{0});
    image[0] = 0xE9;
    image[12] = chip;
    const std::uint8_t magic[] = {0x32, 0x54, 0xCD, 0xAB};
    std::copy(std::begin(magic), std::end(magic), image.begin() + 32);
    std::copy(project.begin(), project.end(), image.begin() + 32 + 48);
    std::fill_n(image.begin() + 32 + 144, 32, seed);
    for (int i = 0; i < 4; ++i) { // The length, in a reserved field.
        image[static_cast<std::size_t>(40 + i)] = static_cast<std::uint8_t>(size >> (8 * i));
    }
    std::uint8_t sum = 0;
    for (std::size_t i = 0; i + 1 < size; ++i) {
        sum = static_cast<std::uint8_t>(sum + image[i]);
    }
    image.back() = static_cast<std::uint8_t>(0U - sum);
    return image;
}
inline update::Digest name_of(std::uint8_t seed) {
    update::Digest name;
    name.fill(seed);
    return name;
}

// Two slots, the boot selection of the SDK and the bootloader. NOR rules: a sector is erased
// before it is written.
struct FakeSlots final : update::Slots {
    static constexpr std::uint32_t sector = 4096;
    struct Entry {
        std::uint32_t sequence = 0; // Zero is erased.
        SlotState state = SlotState::none;
        std::uint8_t slot() const { return static_cast<std::uint8_t>((sequence - 1) % 2); }
    };

    explicit FakeSlots(Supply &power, std::uint32_t capacity_bytes = 16 * sector)
        : supply(power), flash{std::vector<std::uint8_t>(capacity_bytes, 0xff),
                               std::vector<std::uint8_t>(capacity_bytes, 0xff)} {}

    void place(std::uint8_t slot, const std::vector<std::uint8_t> &image) {
        std::fill(flash[slot].begin(), flash[slot].end(), std::uint8_t{0xff});
        std::copy(image.begin(), image.end(), flash[slot].begin());
    }
    bool complete(std::uint8_t slot) const {
        const auto &bytes = flash[slot];
        std::uint32_t size = 0;
        std::memcpy(&size, &bytes[40], 4);
        std::uint8_t sum = 0;
        for (std::uint32_t i = 0; i < size && i < bytes.size(); ++i) {
            sum = static_cast<std::uint8_t>(sum + bytes[i]);
        }
        return bytes[0] == 0xE9 && size <= bytes.size() && sum == 0;
    }
    update::Digest running_app() const {
        update::Digest name;
        std::copy_n(flash[running].begin() + 32 + 144, name.size(), name.begin());
        return name;
    }
    std::optional<std::size_t> next() const {
        std::optional<std::size_t> best;
        for (std::size_t i = 0; i < 2; ++i) {
            const auto &entry = entries[i];
            if (entry.sequence != 0 && entry.state != SlotState::invalid &&
                entry.state != SlotState::aborted &&
                (!best || entry.sequence > entries[*best].sequence)) {
                best = i;
            }
        }
        return best;
    }
    // A reset of any kind. False: no app starts.
    bool boot() {
        supply = {};
        open = false;
        for (auto &entry : entries) {
            if (entry.state == SlotState::pending) {
                entry.state = SlotState::aborted;
            }
        }
        const auto chosen = next();
        running = chosen ? entries[*chosen].slot() : std::uint8_t{0};
        if (!complete(running)) {
            running ^= 1U;
            return complete(running);
        }
        if (chosen && entries[*chosen].state == SlotState::fresh) {
            entries[*chosen].state = SlotState::pending;
        }
        return true;
    }

    Status look(update::SlotView &view) noexcept override {
        view = {};
        view.running = running;
        for (const auto &entry : entries) {
            if (entry.sequence != 0) {
                view.state[entry.slot()] = entry.state;
            }
        }
        view.can_return = view.other() == SlotState::valid && complete(view.spare());
        return Status::ok;
    }
    std::uint32_t capacity() const noexcept override {
        return static_cast<std::uint32_t>(flash[0].size());
    }
    Status read(std::uint8_t slot, std::uint32_t offset, std::uint8_t *output,
                std::size_t size) noexcept override {
        if (supply.out || offset + size > flash[slot].size()) {
            return Status::io_error;
        }
        std::copy_n(flash[slot].begin() + offset, size, output);
        if (flip_at_read && *flip_at_read >= offset && *flip_at_read < offset + size) {
            output[*flip_at_read - offset] ^= 1U;
        }
        return Status::ok;
    }
    Status begin() noexcept override {
        // As the SDK: not on trial, and the entry of the slot goes first.
        for (auto &entry : entries) {
            if (entry.sequence != 0 && entry.slot() != running) {
                if (!supply.change()) {
                    return Status::io_error;
                }
                entry = {};
            }
        }
        open = true;
        written = 0;
        return Status::ok;
    }
    Status write(const std::uint8_t *input, std::size_t size) noexcept override {
        auto &target = flash[1U - running];
        for (std::size_t i = 0; i < size; ++i, ++written) {
            if (!open || written >= target.size() || broken_at == written) {
                return Status::io_error;
            }
            if (written % sector == 0) {
                if (!supply.change()) {
                    return Status::io_error;
                }
                std::fill_n(target.begin() + written, sector, std::uint8_t{0xff});
            }
            if (written % 256 == 0 && !supply.change()) {
                return Status::io_error;
            }
            target[written] = input[i];
        }
        return Status::ok;
    }
    Status finish() noexcept override {
        const bool good = open && !supply.out && complete(static_cast<std::uint8_t>(1U - running));
        open = false;
        return good ? Status::ok : Status::corrupt;
    }
    void abandon() noexcept override { open = false; }
    Status select_other() noexcept override {
        ++selects;
        const auto now = next();
        const std::uint32_t top = std::max(entries[0].sequence, entries[1].sequence);
        const std::uint32_t sequence =
            top + (top % 2 == running ? 2U : 1U); // Its slot is the other one.
        return refuse_select ? Status::io_error
                             : rewrite(now ? 1 - *now : 0, {sequence, SlotState::fresh});
    }
    Status confirm_running() noexcept override { return mark(SlotState::valid); }
    Status reject_running() noexcept override {
        update::SlotView view;
        look(view);
        return view.can_return ? mark(SlotState::invalid) : Status::unavailable;
    }
    Status mark(SlotState state) {
        for (std::size_t i = 0; i < 2; ++i) {
            if (entries[i].sequence != 0 && entries[i].slot() == running) {
                return rewrite(i, {entries[i].sequence, state});
            }
        }
        return Status::not_found;
    }
    Status rewrite(std::size_t index, Entry entry) {
        if (!supply.change()) {
            return Status::io_error;
        }
        entries[index] = {}; // The erase.
        if (!supply.change()) {
            return Status::io_error;
        }
        entries[index] = entry;
        return Status::ok;
    }

    Supply &supply;
    std::array<std::vector<std::uint8_t>, 2> flash;
    std::array<Entry, 2> entries{};
    std::uint8_t running = 0;
    std::uint32_t written = 0;
    std::optional<std::uint32_t> broken_at{}, flip_at_read{};
    bool open = false, refuse_select = false;
    int selects = 0;
};

} // namespace mikrobi::test

#endif
