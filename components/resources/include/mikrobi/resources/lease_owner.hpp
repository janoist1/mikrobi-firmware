#ifndef MIKROBI_RESOURCES_LEASE_OWNER_HPP
#define MIKROBI_RESOURCES_LEASE_OWNER_HPP

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/types.hpp"

#include <atomic>
#include <cstdint>

namespace mikrobi::resources {

enum class Resource { dma, ble, camera, tls_handshake, flash };
enum class RadioState { offline, connected, busy };
enum class LeaseUse { optional, voice };

struct Capabilities {
    std::uint32_t internal_free{};
    std::uint32_t internal_largest{};
    std::uint32_t dma_largest{};
    std::uint32_t psram_largest{};
    RadioState radio = RadioState::offline;
};

// Conservative peak and remaining floors supplied by the adapter. Internal bytes include
// DMA allocations. Remaining largest blocks must account for fragmentation at peak use.
struct Footprint {
    std::uint32_t internal_bytes{};
    std::uint32_t internal_block{};
    std::uint32_t dma_block{};
    std::uint32_t dma_largest_after{};
    std::uint32_t psram_largest_after{};
};

struct LeaseRequest {
    Resource resource{};
    LeaseUse use = LeaseUse::optional;
    Footprint peak{};
    hal::MonotonicTime queued_at{};
    hal::Deadline deadline{};
};

struct Lease {
    std::uint32_t generation{};
    explicit operator bool() const noexcept { return generation != 0; }
};

enum class Denial {
    none,
    invalid,
    expired,
    busy,
    voice_active,
    radio_busy,
    radio_offline,
    internal_floor,
    internal_block,
    dma_block,
    dma_floor,
    psram_floor,
    generations_exhausted,
};

struct Admission {
    Lease lease{};
    Denial reason = Denial::none;
    std::uint32_t retry_us{};
};

// One arbiter serializes resource peaks across all five lease types. The reserved voice path
// publishes intent independently of the current holder and can use permanent pools immediately.
// Optional holders check voice_active() at bounded checkpoints and stop and drain on yield.
// A voice-owned cold handshake or DMA acquisition still needs the exclusive peak slot.
//
// Claims can race. Only the current holder's serialized HAL owner changes its callback count
// or stops/releases it. Reserve a callback before submission and account for it exactly once
// after terminal callback return or immediate submission rejection. Stop on completion, timeout
// or cancellation. Release is allowed only after stop and drain. Nothing expires a live lease.
class LeaseOwner {
  public:
    static constexpr std::uint32_t retry_interval_us = 10'000;
    static constexpr std::uint32_t max_queue_us = 1'000'000;
    static constexpr std::uint32_t max_callbacks = 255;

    // The single voice owner calls this on entry and exit. It makes no calls into workers.
    void set_voice_active(bool active) noexcept;
    bool voice_active() const noexcept;
    // Retry with fresh capabilities and the original queued_at/deadline. At the earlier of
    // the deadline and max_queue_us, return a terminal expiry even under continuous demand.
    Admission try_claim(const LeaseRequest &request, const Capabilities &capabilities,
                        hal::MonotonicTime now) noexcept;

    bool reserve_callback(Lease lease) noexcept;
    bool callback_drained(Lease lease) noexcept;
    bool stop(Lease lease) noexcept;
    bool release(Lease lease) noexcept;
    std::uint32_t rejected() const noexcept;

  private:
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    static constexpr std::uint32_t voice_bit = 1U;
    static constexpr std::uint32_t held_bit = 2U;
    static constexpr std::uint32_t draining_bit = 4U;
    static constexpr std::uint32_t one_callback = 8U;
    static constexpr unsigned generation_shift = 11;
    static constexpr std::uint32_t last_generation = UINT32_MAX >> generation_shift;

    static constexpr bool held(std::uint32_t state) noexcept { return (state & held_bit) != 0; }
    static constexpr bool draining(std::uint32_t state) noexcept {
        return (state & draining_bit) != 0;
    }
    static constexpr std::uint32_t pending(std::uint32_t state) noexcept {
        return (state / one_callback) & max_callbacks;
    }
    static constexpr bool owns(std::uint32_t state, Lease lease) noexcept {
        return held(state) && state >> generation_shift == lease.generation;
    }
    static void check_state(std::uint32_t state) noexcept {
        MIKROBI_INVARIANT(held(state) || (!draining(state) && pending(state) == 0));
        MIKROBI_INVARIANT(!held(state) || state >> generation_shift != 0);
    }
    static void ensure_claim(std::uint32_t previous, std::uint32_t next, Lease lease) noexcept {
        MIKROBI_REQUIRE(!held(previous));
        MIKROBI_ENSURE(owns(next, lease) && pending(next) == 0 && !draining(next));
        check_state(next);
    }
    static void ensure_release(std::uint32_t previous, std::uint32_t next, Lease lease) noexcept {
        MIKROBI_REQUIRE(owns(previous, lease) && draining(previous) && pending(previous) == 0);
        MIKROBI_ENSURE(!held(next) && next >> generation_shift == lease.generation);
        check_state(next);
    }

    Admission deny(Denial reason, std::uint32_t retry_us = 0) noexcept;
    Admission claim_slot(LeaseUse use, std::uint32_t retry_us) noexcept;

    // One holder bit for the shared peak slot. Voice updates only the independent voice bit.
    std::atomic<std::uint32_t> state_{0};
    std::atomic<std::uint32_t> rejected_{0};
};

} // namespace mikrobi::resources

#endif
