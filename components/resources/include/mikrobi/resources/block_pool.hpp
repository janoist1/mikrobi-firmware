#ifndef MIKROBI_RESOURCES_BLOCK_POOL_HPP
#define MIKROBI_RESOURCES_BLOCK_POOL_HPP

#include "mikrobi/contract/contract.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace mikrobi::resources {

enum class BlockUse { media, control };

struct BlockHandle {
    std::size_t index{};
    std::uint32_t generation{};
    explicit operator bool() const noexcept { return generation != 0; }
};

// Bind exclusive, caller-owned backing storage once, before publishing the pool to workers.
// A null backing store represents failed provisioning. The caller can retry initialization.
// Transfer the handle and exclusive data access together. Stop all access and drain any HAL
// loan before release. Handles are scoped to this pool and cannot survive its destruction.
// Claims and returns can overlap on different workers. A claim scans each eligible slot at
// most once. At the generation limit a returned slot stays free and is no longer claimable.
template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
class BlockPool {
    static_assert(Extent > 0 && Capacity > 0 && ControlReserve <= Capacity);
#ifndef MIKROBI_SDK_ATOMICS // See tools/build/CMakeLists.txt.
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
#endif

  public:
    using Block = std::array<Element, Extent>;
    using Storage = std::array<Block, Capacity>;
    struct Counts {
        // Free counts unowned slots, including generation-exhausted slots.
        std::size_t free{};
        std::size_t owned{};
        std::size_t control_free{}; // Unowned slots in the control reserve.
    };

    bool initialize(Storage *storage) noexcept;
    // Scans once. A slot returned during the scan can be missed, so an empty handle means retry.
    BlockHandle try_claim(BlockUse use) noexcept;
    Block *get(BlockHandle handle) noexcept;
    const Block *get(BlockHandle handle) const noexcept;
    bool release(BlockHandle handle) noexcept;

    // Sample with workers quiescent for an inventory at a single instant.
    Counts counts() const noexcept {
        MIKROBI_REQUIRE(storage_ != nullptr);
        Counts result{};
        if (storage_ == nullptr) {
            return result;
        }
        for (std::size_t index = 0; index < Capacity; ++index) {
            if (owned(states_[index].load())) {
                ++result.owned;
            } else {
                ++result.free;
                if (index < ControlReserve) {
                    ++result.control_free;
                }
            }
        }
        MIKROBI_INVARIANT(result.free + result.owned == Capacity);
        MIKROBI_INVARIANT(result.control_free <= ControlReserve);
        return result;
    }

  private:
    // Low bit marks exclusive ownership. A slot has exactly one atomic state.
    static constexpr std::uint32_t last_generation = UINT32_MAX >> 1;
    static constexpr bool owned(std::uint32_t state) noexcept { return (state & 1U) != 0; }
    static constexpr std::uint32_t owner_state(std::uint32_t generation) noexcept {
        return (generation << 1) | 1U;
    }
    static void ensure_claim(BlockUse use, BlockHandle handle, std::uint32_t previous) noexcept {
        MIKROBI_REQUIRE(handle.index < Capacity && !owned(previous));
        MIKROBI_ENSURE(handle.generation == (previous >> 1) + 1U);
        MIKROBI_INVARIANT(use == BlockUse::control || handle.index >= ControlReserve);
    }
    static void ensure_return(BlockHandle handle, std::uint32_t previous,
                              std::uint32_t next) noexcept {
        MIKROBI_REQUIRE(handle.index < Capacity && handle.generation != 0);
        // The atomic transition must match the caller's generation before clearing ownership.
        MIKROBI_INVARIANT(previous == owner_state(handle.generation));
        MIKROBI_ENSURE(!owned(next) && next >> 1 == handle.generation);
    }

    bool valid(BlockHandle handle) const noexcept;
    bool owns(BlockHandle handle) const noexcept;
    static bool return_slot(std::atomic<std::uint32_t> &slot, BlockHandle handle) noexcept;

    Storage *storage_ = nullptr;
    std::array<std::atomic<std::uint32_t>, Capacity> states_{};
};

template <std::size_t Bytes, std::size_t Capacity, std::size_t ControlReserve>
using PacketPool = BlockPool<std::uint8_t, Bytes, Capacity, ControlReserve>;

template <std::size_t Samples, std::size_t Capacity, std::size_t ControlReserve = 0>
using PcmPool = BlockPool<std::int16_t, Samples, Capacity, ControlReserve>;

template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
bool BlockPool<Element, Extent, Capacity, ControlReserve>::initialize(Storage *storage) noexcept {
    if (storage == nullptr || storage_ != nullptr) {
        return false;
    }
    for (auto &slot : states_) {
        slot.store(0, std::memory_order_relaxed);
    }
    storage_ = storage;
    MIKROBI_ENSURE(counts().free == Capacity && counts().control_free == ControlReserve);
    return true;
}

template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
BlockHandle BlockPool<Element, Extent, Capacity, ControlReserve>::try_claim(BlockUse use) noexcept {
    if (storage_ == nullptr) {
        return {};
    }
    const auto first = use == BlockUse::control ? 0 : ControlReserve;
    for (std::size_t index = first; index < Capacity; ++index) {
        auto previous = states_[index].load(std::memory_order_relaxed);
        if (owned(previous) || previous >> 1 == last_generation) {
            continue;
        }
        const BlockHandle handle{index, (previous >> 1) + 1U};
        if (states_[index].compare_exchange_strong(previous, owner_state(handle.generation),
                                                   std::memory_order_acquire,
                                                   std::memory_order_relaxed)) {
            ensure_claim(use, handle, previous);
            return handle;
        }
    }
    return {};
}

template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
bool BlockPool<Element, Extent, Capacity, ControlReserve>::valid(
    BlockHandle handle) const noexcept {
    return storage_ != nullptr && handle.index < Capacity && handle.generation != 0 &&
           handle.generation <= last_generation;
}

template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
bool BlockPool<Element, Extent, Capacity, ControlReserve>::owns(BlockHandle handle) const noexcept {
    return valid(handle) &&
           states_[handle.index].load(std::memory_order_acquire) == owner_state(handle.generation);
}

template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
auto BlockPool<Element, Extent, Capacity, ControlReserve>::get(BlockHandle handle) noexcept
    -> Block * {
    return owns(handle) ? &(*storage_)[handle.index] : nullptr;
}

template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
auto BlockPool<Element, Extent, Capacity, ControlReserve>::get(BlockHandle handle) const noexcept
    -> const Block * {
    return owns(handle) ? &(*storage_)[handle.index] : nullptr;
}

template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
bool BlockPool<Element, Extent, Capacity, ControlReserve>::return_slot(
    std::atomic<std::uint32_t> &slot, BlockHandle handle) noexcept {
    auto previous = owner_state(handle.generation);
    const auto next = previous & ~1U;
    if (!slot.compare_exchange_strong(previous, next, std::memory_order_release,
                                      std::memory_order_relaxed)) {
        return false;
    }
    ensure_return(handle, previous, next);
    return true;
}

template <typename Element, std::size_t Extent, std::size_t Capacity, std::size_t ControlReserve>
bool BlockPool<Element, Extent, Capacity, ControlReserve>::release(BlockHandle handle) noexcept {
    return valid(handle) && return_slot(states_[handle.index], handle);
}

} // namespace mikrobi::resources

#endif
