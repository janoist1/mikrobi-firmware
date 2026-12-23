#ifndef MIKROBI_WAKE_QUEUE_HPP
#define MIKROBI_WAKE_QUEUE_HPP

#include <array>
#include <atomic>
#include <cstdint>

#include "mikrobi/wake/engine.hpp"

namespace mikrobi::wake {

// From the audio task to the task of the detector. It never blocks: a full queue drops the new
// block. Positions count samples on the capture clock, so the detector sees every missing block,
// whether it was dropped here or never offered. One task pushes, one other task takes.
//
// Keep it in internal RAM, because of the atomics. The store may be in PSRAM.
class Queue {
  public:
    struct Heard {
        std::uint64_t first{};
        Block pcm{};
    };
    using Store = std::array<Heard, 16>; // 160 ms

    explicit Queue(Store &store) noexcept : store_(store) {}

    void push(std::uint64_t first, const Block &pcm) noexcept;
    // The oldest block, or null. Valid until pop.
    const Heard *front() const noexcept;
    void pop() noexcept;
    std::uint32_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

  private:
    Store &store_;
    std::atomic<std::uint32_t> pushed_{0}, taken_{0}, dropped_{0};
};

} // namespace mikrobi::wake

#endif
