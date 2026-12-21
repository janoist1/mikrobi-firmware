#include "mikrobi/resources/lease_owner.hpp"

#include <algorithm>
#include <cstdint>

namespace mikrobi::resources {
namespace {

constexpr std::uint32_t kib = 1024;
constexpr std::uint32_t connected_floor = 95 * kib;
constexpr std::uint32_t mixed_floor = 40 * kib;
constexpr std::uint32_t dma_floor = 32 * kib;
constexpr std::uint32_t camera_largest = 36 * kib;
constexpr std::uint32_t psram_floor = 1024 * kib;

std::uint32_t internal_peak(const LeaseRequest &request) noexcept {
    // Count DMA inside the internal footprint. Use trial minima for late camera and BLE.
    const auto minimum = request.resource == Resource::ble      ? 45 * kib
                         : request.resource == Resource::camera ? 30 * kib
                                                                : 0U;
    const auto &peak = request.peak;
    return std::max({peak.internal_bytes, peak.internal_block, peak.dma_block, minimum});
}

Denial check_memory(const LeaseRequest &request, const Capabilities &cap,
                    std::uint32_t internal_after) noexcept {
    const auto &peak = request.peak;
    if (cap.radio == RadioState::connected && request.use == LeaseUse::optional &&
        cap.internal_free < connected_floor) {
        return Denial::internal_floor;
    }
    if (peak.internal_block > cap.internal_largest) {
        return Denial::internal_block;
    }
    const auto dma_needed =
        std::max(peak.dma_block, request.resource == Resource::camera ? camera_largest : 0U);
    if (cap.dma_largest < dma_needed) {
        return Denial::dma_block;
    }
    if (internal_after < mixed_floor) {
        return Denial::internal_floor;
    }
    if (peak.dma_largest_after < dma_floor) {
        return Denial::dma_floor;
    }
    if (request.use == LeaseUse::optional && peak.psram_largest_after < psram_floor) {
        return Denial::psram_floor;
    }
    return Denial::none;
}

Denial preflight(const LeaseRequest &request, const Capabilities &cap,
                 std::uint32_t min_cpu_headroom_us) noexcept {
    const auto internal_after =
        cap.internal_free - std::min(cap.internal_free, internal_peak(request));
    const auto &peak = request.peak;
    if (cap.internal_largest > cap.internal_free || cap.dma_largest > cap.internal_largest ||
        peak.dma_largest_after > cap.dma_largest || peak.dma_largest_after > internal_after ||
        peak.psram_largest_after > cap.psram_largest) {
        return Denial::invalid;
    }
    if (cap.radio == RadioState::busy) {
        return Denial::radio_busy;
    }
    if (request.resource == Resource::tls_handshake && cap.radio == RadioState::offline) {
        return Denial::radio_offline;
    }
    if (request.use == LeaseUse::optional && cap.cpu_headroom_us < min_cpu_headroom_us) {
        return Denial::cpu_headroom;
    }
    return check_memory(request, cap, internal_after);
}

} // namespace

void LeaseOwner::set_voice_active(bool active) noexcept {
    if (active) {
        state_.fetch_or(voice_bit);
    } else {
        state_.fetch_and(~voice_bit);
    }
}

bool LeaseOwner::voice_active() const noexcept { return (state_.load() & voice_bit) != 0; }

Admission LeaseOwner::deny(Denial reason, std::uint32_t retry_us) noexcept {
    rejected_.fetch_add(1, std::memory_order_relaxed);
    return {{}, reason, retry_us};
}

Admission LeaseOwner::try_claim(const LeaseRequest &request, const Capabilities &capabilities,
                                hal::MonotonicTime now) noexcept {
    const bool voice_resource =
        request.resource == Resource::dma || request.resource == Resource::tls_handshake;
    if (request.queued_at.us > now.us ||
        (request.use == LeaseUse::voice && (!voice_resource || !voice_active()))) {
        return deny(Denial::invalid);
    }
    const auto age = now.us - request.queued_at.us;
    if (request.deadline.expired(now) || age >= max_queue_us) {
        return deny(Denial::expired);
    }
    const auto retry = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        {retry_interval_us, request.deadline.at.us - now.us, max_queue_us - age}));
    const auto reason = preflight(request, capabilities, min_cpu_headroom_us_);
    if (reason != Denial::none) {
        return deny(reason, reason == Denial::invalid ? 0U : retry);
    }
    return claim_slot(request.use, retry);
}

Admission LeaseOwner::claim_slot(LeaseUse use, std::uint32_t retry_us) noexcept {
    auto previous = state_.load();
    check_state(previous);
    const bool voice = (previous & voice_bit) != 0;
    if (use == LeaseUse::optional && voice) {
        return deny(Denial::voice_active, retry_us);
    }
    if (use == LeaseUse::voice && !voice) {
        return deny(Denial::invalid);
    }
    if (held(previous)) {
        return deny(Denial::busy, retry_us);
    }
    const auto generation = previous >> generation_shift;
    if (generation == last_generation) {
        return deny(Denial::generations_exhausted);
    }
    const auto next = ((generation + 1U) << generation_shift) | held_bit | (previous & voice_bit);
    if (!state_.compare_exchange_strong(previous, next)) {
        const bool voice_now = (previous & voice_bit) != 0;
        if (use == LeaseUse::voice && !voice_now) {
            return deny(Denial::invalid);
        }
        return deny(use == LeaseUse::optional && voice_now ? Denial::voice_active : Denial::busy,
                    retry_us);
    }
    const Lease lease{generation + 1U};
    ensure_claim(previous, next, lease);
    return {lease, Denial::none, 0};
}

bool LeaseOwner::reserve_callback(Lease lease) noexcept {
    auto state = state_.load();
    do {
        if (!owns(state, lease) || draining(state) || pending(state) == max_callbacks) {
            return false;
        }
    } while (!state_.compare_exchange_weak(state, state + one_callback));
    return true;
}

bool LeaseOwner::callback_drained(Lease lease) noexcept {
    auto state = state_.load();
    do {
        if (!owns(state, lease) || pending(state) == 0) {
            return false;
        }
    } while (!state_.compare_exchange_weak(state, state - one_callback));
    return true;
}

bool LeaseOwner::stop(Lease lease) noexcept {
    auto state = state_.load();
    do {
        if (!owns(state, lease)) {
            return false;
        }
    } while (!state_.compare_exchange_weak(state, state | draining_bit));
    return true;
}

bool LeaseOwner::release(Lease lease) noexcept {
    auto state = state_.load();
    constexpr auto mask = ~(held_bit | draining_bit);
    do {
        if (!owns(state, lease) || !draining(state) || pending(state) != 0) {
            return false;
        }
    } while (!state_.compare_exchange_weak(state, state & mask));
    ensure_release(state, state & mask, lease);
    return true;
}

std::uint32_t LeaseOwner::rejected() const noexcept {
    return rejected_.load(std::memory_order_relaxed);
}

} // namespace mikrobi::resources
