#include "mikrobi/audio/driver/ring.hpp"

#include "mikrobi/contract/contract.hpp"

#include <algorithm>

namespace mikrobi::audio::driver {
namespace {
constexpr std::uint64_t round_us = std::uint64_t{ring_blocks} * block_us;
// The two clocks may differ by this much per notice, 1 %.
constexpr std::uint64_t drift_us = 100;
} // namespace

bool Notices::pop(Notice &notice) noexcept {
    const auto tail = tail_.load(std::memory_order_relaxed);
    if (tail == head_.load(std::memory_order_acquire)) {
        return false;
    }
    notice = items_[tail % capacity];
    tail_.store(tail + 1, std::memory_order_release);
    return true;
}

void Notices::clear() noexcept {
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
}

// Complete when the first buffer returns after all others. If it returns earlier, a notice was
// missing and the order is not trusted.
void Ring::learn(const Notice &notice) noexcept {
    if (known_ != 0 && notice.buffer == buffers_[known_ - 1]) {
        return; // Reported twice, or whole rounds later. The order holds in both cases.
    }
    const auto known = buffers_.begin() + known_;
    if (std::find(buffers_.begin(), known, notice.buffer) == known && known_ < ring_blocks) {
        buffers_[known_++] = notice.buffer;
        return;
    }
    if (known_ == ring_blocks && notice.buffer == buffers_[0]) {
        ready_ = true; // The DMA works on the second buffer now. That is block 0.
        end_ = notice.at;
        return;
    }
    buffers_[0] = notice.buffer;
    known_ = 1;
}

Ring::Result Ring::advance(const Notice &notice) noexcept {
    if (notice.buffer == nullptr) {
        return Result::failed;
    }
    if (!ready_) {
        learn(notice);
        return Result::learning;
    }
    const auto found = std::find(buffers_.begin(), buffers_.end(), notice.buffer);
    if (found == buffers_.end()) {
        return Result::failed;
    }
    const auto slot = static_cast<unsigned>(found - buffers_.begin());
    const auto next = static_cast<unsigned>((completed_ + 1) % ring_blocks);
    const auto gap = (slot + ring_blocks - next) % ring_blocks;
    // The SDK clears the interrupt before it reads the address, so two interrupts can report the
    // same buffer. They are less than one block apart, and a real round takes six.
    if (gap == ring_blocks - 1 && notice.at.us < end_.us + round_us / 2) {
        return Result::repeated;
    }
    skipped_ = gap;
    auto expected = end_.us + (skipped_ + 1) * block_us;
    if (notice.at.us > expected) {
        // The SDK reports the latest finished descriptor, so the notice is less than one block
        // late. The end of the last one may be as late. Everything above that is whole rounds.
        const auto rounds = (notice.at.us - expected + block_us) / round_us;
        skipped_ += rounds * ring_blocks;
        expected += rounds * round_us;
    }
    completed_ += skipped_ + 1;
    end_.us = std::min(notice.at.us, expected + drift_us);
    MIKROBI_ENSURE(buffer(completed_ - 1) == notice.buffer);
    return Result::done;
}

} // namespace mikrobi::audio::driver
