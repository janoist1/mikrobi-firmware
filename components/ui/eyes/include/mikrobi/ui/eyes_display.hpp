#ifndef MIKROBI_UI_EYES_DISPLAY_HPP
#define MIKROBI_UI_EYES_DISPLAY_HPP

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/display.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/ui/eyes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace mikrobi::ui {

struct EyesConfig {
    Geometry size{};
    std::uint16_t pool_id{};
    // The last generation any earlier owner used on the same port.
    hal::Generation after{};
    std::uint32_t seed{};
    std::uint64_t frame_us{80'000};  // 12.5 frames per second.
    std::uint64_t strip_us{100'000}; // One transfer must return before this limit.
};

struct EyesFeedback {
    std::uint64_t presented{};
    // Frames that began and did not complete. Late, refused and superseded ones are included.
    std::uint64_t dropped{};
    std::uint64_t late{};
    std::uint64_t refused{};
    std::uint64_t superseded{};
    // Frame ticks that passed without a draw because the owner or the sink was slow.
    std::uint64_t skipped{};
    // How long the panel had been behind the animation when a frame completed.
    std::uint64_t redraw_age_us{};
    std::uint64_t max_redraw_age_us{};
    // From show() with a new activity to the end of the first frame that contains it.
    std::uint64_t activity_age_us{};
    std::uint64_t max_activity_age_us{};
    hal::MonotonicTime transfer_observed{};
};

// The serialized display owner that follows BootDisplay. Hand over the port and both pool slots
// after the previous owner drained. Keep everything alive through drain.
//
// Frames start on a fixed tick or at once for a new activity, and send only changed rectangles.
// No frame is queued: ticks that pass during a slow transfer are skipped. After a drop the
// affected rectangles stay stale until a later complete frame has repainted them.
class EyesDisplay {
  public:
    EyesDisplay(hal::Display &port, const hal::MonotonicClock &clock, StripPool &pool,
                const EyesConfig &config) noexcept;
    EyesDisplay(const EyesDisplay &) = delete;
    EyesDisplay &operator=(const EyesDisplay &) = delete;
    ~EyesDisplay() { MIKROBI_INVARIANT(drained()); }

    // Constant work, no drawing. Returns invalid for an unsupported configuration.
    hal::Status show(const VisibleState &state) noexcept;
    // Poll the port once, then paint and submit at most one strip. Never waits.
    void poll() noexcept;
    // Stop drawing while the panel is dimmed or another owner uses it. Drain with poll().
    void pause() noexcept;
    // Repaint everything at the next poll.
    void resume() noexcept;

    const EyesFeedback &feedback() const noexcept { return feedback_; }
    // How long the panel has been behind the animation. Keeps growing while the sink stalls.
    std::uint64_t redraw_age_us() const noexcept;
    hal::Generation last_generation() const noexcept { return latest_; }
    std::size_t in_flight() const noexcept;
    bool drained() const noexcept { return !active() && in_flight() == 0; }

  private:
    // Entry 0 is the whole screen, the others are the regions.
    using Areas = std::array<Rect, region_count + 1>;

    bool active() const noexcept { return current_.generation.value != 0; }
    bool pending() const noexcept;
    void tick() noexcept;
    void begin(hal::MonotonicTime at) noexcept;
    void submit() noexcept;
    void advance(int rows) noexcept;
    void complete(const hal::BufferCompletion &event) noexcept;
    void finish(hal::MonotonicTime now) noexcept;
    void expire() noexcept;
    void drop(hal::Status reason, bool refused = false) noexcept;
    void invalidate() noexcept;
    void check() const noexcept;

    hal::Display &port_;
    const hal::MonotonicClock &clock_;
    StripPool &pool_;
    const EyesConfig config_;
    const bool supported_;
    Eyes eyes_;
    Scene shown_{};   // The panel shows this outside the stale areas.
    Scene drawing_{}; // Snapshot of the frame in progress.
    Areas stale_{};
    Areas dirty_{};
    std::size_t area_{}; // Progress inside dirty_.
    int row_{};
    std::array<hal::Operation, 2> loans_{};
    hal::Operation current_{};
    hal::Generation latest_{};
    hal::Deadline deadline_{};
    std::uint32_t expected_bytes_{};
    hal::MonotonicTime due_{};
    hal::MonotonicTime frame_at_{};
    hal::MonotonicTime current_at_{}; // The panel matched the animation at this time.
    hal::MonotonicTime activity_at_{};
    std::uint64_t activity_{}; // Counts activity changes.
    std::uint64_t frame_activity_{};
    std::uint64_t seen_activity_{};
    bool urgent_{true}; // Draw at the next poll instead of the next tick.
    bool frame_urgent_{};
    bool paused_{};
    EyesFeedback feedback_{};
};

} // namespace mikrobi::ui
#endif
