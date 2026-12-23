#ifndef MIKROBI_UI_BOOT_HPP
#define MIKROBI_UI_BOOT_HPP

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/display.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace mikrobi::ui {

enum class Face { booting, offline, wake_acknowledged, failure };

struct Geometry {
    std::uint16_t width;
    std::uint16_t height;
};

struct Strip;
// Draw the rows of one strip of a face. At least 16 pixels per axis.
void draw(Strip strip, Geometry size, Face face) noexcept;

// Two 4 KiB slots, compatible with the storage of a reserved FW-006 RGB565 pool.
// The second can serve a new generation while a retired transfer drains.
using StripSlot = std::array<std::uint16_t, 2048>;
using StripPool = std::array<StripSlot, 2>;

struct Feedback {
    std::uint64_t presented{};
    std::uint64_t dropped{};
    std::uint64_t late{};
    std::uint64_t refused{};
    hal::Generation last_presented{};
    hal::MonotonicTime transfer_observed{};
    // Only independent panel observation could supply this timestamp.
    std::optional<hal::MonotonicTime> visible_on_panel{};
};

// One serialized display owner. Reserve both slots exclusively and bind the same
// pool ID, storage and clock to the port. Keep everything alive through drain.
// Each attempt uses a fresh increasing frame generation. One deadline covers all
// strips. A drop can leave a partial image, so every new frame starts at row zero.
class BootDisplay {
  public:
    BootDisplay(hal::Display &port, const hal::MonotonicClock &clock, Geometry size,
                std::uint16_t pool_id, StripPool &pool) noexcept
        : port_(port), clock_(clock), size_(size), pool_id_(pool_id), pool_(pool) {}
    BootDisplay(const BootDisplay &) = delete;
    BootDisplay &operator=(const BootDisplay &) = delete;
    ~BootDisplay() { MIKROBI_INVARIANT(drained()); }

    // At least 16 pixels per axis and a full row per slot. Success loans the
    // first strip. Rejection counts one drop and takes no slot. No frame queue.
    hal::Status show(Face face, hal::Generation frame, hal::Deadline deadline) noexcept;
    // Poll once, then submit at most one more strip outside the callback.
    void poll() noexcept;
    // Fence immediately. Retired loans remain read-only until their own callback.
    void cancel(hal::Generation through) noexcept;
    const Feedback &feedback() const noexcept { return feedback_; }
    std::size_t in_flight() const noexcept;
    bool drained() const noexcept { return !active() && in_flight() == 0; }

  private:
    bool active() const noexcept { return current_.generation.value != 0; }
    bool pending() const noexcept;
    void check() const noexcept {
        MIKROBI_INVARIANT(in_flight() <= pool_.size());
        MIKROBI_INVARIANT(!active() || current_.generation.value <= latest_);
        MIKROBI_INVARIANT(!active() || (next_y_ > 0 && next_y_ <= size_.height));
        // A composition poll may have returned a non-final strip before our next tick.
        MIKROBI_INVARIANT(!active() || pending() || next_y_ < size_.height);
        MIKROBI_INVARIANT(feedback_.late + feedback_.refused <= feedback_.dropped);
    }
    void lend(hal::Operation &slot) noexcept {
        MIKROBI_REQUIRE(active() && !pending());
        MIKROBI_REQUIRE(slot.generation.value == 0);
        slot = current_;
        MIKROBI_ENSURE(pending());
    }
    void complete(const hal::BufferCompletion &event) noexcept;
    hal::Status submit() noexcept;
    void expire() noexcept;
    hal::Status drop(hal::Status reason, bool refused = false) noexcept;

    hal::Display &port_;
    const hal::MonotonicClock &clock_;
    const Geometry size_;
    const std::uint16_t pool_id_;
    StripPool &pool_;
    std::array<hal::Operation, 2> loans_{};
    std::uint64_t latest_{};
    hal::Operation current_{};
    hal::Deadline deadline_{};
    Face face_{};
    std::uint16_t next_y_{};
    std::uint32_t expected_bytes_{};
    Feedback feedback_{};
};

} // namespace mikrobi::ui
#endif
