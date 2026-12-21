#ifndef MIKROBI_HOST_PLATFORM_BUFFER_POOL_HPP
#define MIKROBI_HOST_PLATFORM_BUFFER_POOL_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/types.hpp"

namespace mikrobi::host {

// Provisioned slots named by hal::BufferHandle. Every slot starts core-owned.
// The core may touch core-owned slots only. A port acquires a slot at admission, touches it only
// while loaned and releases it once, right before the terminal callback. The loan flag is atomic
// so that ports with different owner threads can share one pool. The bytes need no other lock.
class BufferPool {
  public:
    BufferPool(std::uint16_t id, std::uint16_t slots, std::uint32_t slot_bytes)
        : id_(id), slot_bytes_(slot_bytes), bytes_(std::size_t{slots} * slot_bytes),
          loaned_(slots) {}
    BufferPool(const BufferPool &) = delete;
    BufferPool &operator=(const BufferPool &) = delete;

    hal::Buffer buffer(std::uint16_t slot) const noexcept { return {{id_, slot}, slot_bytes_}; }

    bool valid(hal::Buffer extent) const noexcept {
        return known(extent.handle) && extent.bytes > 0 && extent.bytes <= slot_bytes_;
    }

    bool loaned(hal::BufferHandle handle) const noexcept {
        return known(handle) && loaned_[handle.slot].load(std::memory_order_acquire);
    }

    // Core access. Null while a port holds the loan.
    std::uint8_t *core_data(hal::BufferHandle handle) noexcept {
        const auto accessible = known(handle) && !loaned(handle);
        MIKROBI_REQUIRE(accessible);
        return accessible ? address(handle) : nullptr;
    }

    // Port access. Null unless the slot is on loan.
    std::uint8_t *port_data(hal::BufferHandle handle) noexcept {
        MIKROBI_REQUIRE(loaned(handle));
        return loaned(handle) ? address(handle) : nullptr;
    }

    // False when another operation already holds the slot.
    bool acquire(hal::BufferHandle handle) noexcept {
        return known(handle) && !loaned_[handle.slot].exchange(true, std::memory_order_acq_rel);
    }

    void release(hal::BufferHandle handle) noexcept {
        MIKROBI_REQUIRE(loaned(handle));
        if (known(handle)) {
            loaned_[handle.slot].store(false, std::memory_order_release);
        }
    }

  private:
    bool known(hal::BufferHandle handle) const noexcept {
        return handle.pool == id_ && handle.slot < loaned_.size();
    }
    std::uint8_t *address(hal::BufferHandle handle) noexcept {
        return bytes_.data() + std::size_t{handle.slot} * slot_bytes_;
    }

    std::uint16_t id_;
    std::uint32_t slot_bytes_;
    std::vector<std::uint8_t> bytes_;
    std::vector<std::atomic<bool>> loaned_;
};

} // namespace mikrobi::host

#endif
