#include "mikrobi/audio/driver/capture.hpp"

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::audio::driver {
namespace {
// The DMA returns to a buffer after ring_blocks - 1 further blocks. One block is spare.
constexpr std::uint64_t intact_us = std::uint64_t{ring_blocks - 2} * block_us;
} // namespace

Capture::Capture(unsigned microphone_slot) noexcept : slot_(microphone_slot) {
    MIKROBI_REQUIRE(microphone_slot < frame_slots);
}

bool Capture::accept(const Notice &notice) noexcept {
    const auto result = ring_.advance(notice);
    if (result != Ring::Result::done) {
        counts_.failed += result == Ring::Result::failed ? 1 : 0;
        return false;
    }
    counts_.missed += ring_.skipped();
    if (notice.bytes != block_bytes) {
        ++counts_.shorted;
        return false;
    }
    return true;
}

bool Capture::intact(hal::MonotonicTime now) const noexcept {
    return now.us < ring_.end().us + intact_us;
}

void Capture::copy(Block &out) const noexcept {
    const auto *sample = ring_.buffer(ring_.completed() - 1) + slot_;
    for (auto &value : out) {
        value = *sample;
        sample += frame_slots;
    }
}

Captured Capture::delivered() noexcept {
    ++counts_.blocks;
    return {{(ring_.completed() - 1) * block_frames}, {ring_.end().us - block_us}};
}

} // namespace mikrobi::audio::driver
