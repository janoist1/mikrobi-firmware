#ifndef MIKROBI_AUDIO_DRIVER_RING_HPP
#define MIKROBI_AUDIO_DRIVER_RING_HPP

#include "mikrobi/hal/types.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace mikrobi::audio::driver {

// One descriptor is 240 frames of two 16-bit slots: 10 ms at 24 kHz, 960 bytes.
constexpr hal::SampleRate sample_rate{24'000};
constexpr unsigned block_frames = 240;
constexpr unsigned frame_slots = 2;
constexpr unsigned block_samples = block_frames * frame_slots;
constexpr std::uint32_t block_bytes = block_samples * sizeof(std::int16_t);
constexpr std::uint32_t block_us = 10'000;
static_assert(std::uint64_t{block_frames} * 1'000'000 == std::uint64_t{block_us} * sample_rate.hz);
// Each direction has its own ring of DMA descriptors.
constexpr unsigned ring_blocks = 6;

using Block = std::array<std::int16_t, block_frames>; // Mono.

// The DMA has finished with one descriptor. A failed transfer has no buffer or the wrong size.
struct Notice {
    std::int16_t *buffer{};
    std::uint32_t bytes{};
    hal::MonotonicTime at{};
};

// Bounded queue from one interrupt to one task. It only loads and stores, so the interrupt needs
// no function outside internal RAM. The object has to be in internal RAM too. A notice that finds
// the queue full is dropped, and the next one shows the gap.
class Notices {
  public:
    static constexpr std::uint32_t capacity = 8;
    static_assert(capacity > ring_blocks);

    [[gnu::always_inline]] void push(const Notice &notice) noexcept {
        const auto head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) != capacity) {
            items_[head % capacity] = notice;
            head_.store(head + 1, std::memory_order_release);
        }
    }
    bool pop(Notice &notice) noexcept;
    // Only while the interrupt is off.
    void clear() noexcept;

  private:
    Notice items_[capacity]{};
    std::atomic<std::uint32_t> head_{};
    std::atomic<std::uint32_t> tail_{};
};

// Numbers the descriptors of one direction since the stream became ready. The SDK does not tell
// the addresses of the ring, so the first round only learns them. After that, the address shows
// skipped descriptors, and the time shows whole rounds.
class Ring {
  public:
    // repeated: the interrupt reported the last buffer once more. Nothing has changed.
    enum class Result : std::uint8_t { learning, failed, repeated, done };

    Result advance(const Notice &notice) noexcept;

    bool ready() const noexcept { return ready_; }
    // Blocks that the DMA has finished. The number of the block that it works on now.
    std::uint64_t completed() const noexcept { return completed_; }
    // Blocks before the last completed one for which no notice came.
    std::uint64_t skipped() const noexcept { return skipped_; }
    // When the last completed block ended. An interrupt only ever comes late, so a late one
    // hardly moves this clock.
    hal::MonotonicTime end() const noexcept { return end_; }
    std::int16_t *buffer(std::uint64_t block) const noexcept {
        return buffers_[static_cast<unsigned>((block + 1) % ring_blocks)];
    }

  private:
    void learn(const Notice &notice) noexcept;

    std::array<std::int16_t *, ring_blocks> buffers_{};
    unsigned known_{};
    bool ready_{};
    std::uint64_t completed_{};
    std::uint64_t skipped_{};
    hal::MonotonicTime end_{};
};

} // namespace mikrobi::audio::driver

#endif
