#ifndef MIKROBI_UI_EYES_DISPLAY_HPP
#define MIKROBI_UI_EYES_DISPLAY_HPP

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/display.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/ui/eyes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace mikrobi::ui {

struct EyesConfig {
    Geometry size{};
    std::uint16_t pool_id{};
    // The last generation any earlier owner used on the same port.
    hal::Generation after{};
    std::uint32_t seed{};
    std::uint64_t frame_us{80'000};  // 12.5 frames per second.
    std::uint64_t strip_us{100'000}; // One transfer must return before this limit.
    Style style{};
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
    // From the tick of the previous complete frame to the end of this one.
    std::uint64_t redraw_age_us{};
    std::uint64_t max_redraw_age_us{};
    // From show() with a new activity to the end of the first frame that contains it or a later
    // activity. The oldest change that no complete frame has shown counts.
    std::uint64_t activity_age_us{};
    std::uint64_t max_activity_age_us{};
    hal::MonotonicTime transfer_observed{};
};

// The serialized display owner that follows BootDisplay. Hand over the port and both pool slots
// after the previous owner drained. Keep everything alive through drain.
//
// Frames start on a fixed tick or at once for a new activity, and send only changed rectangles.
// No frame is queued: ticks that pass during a slow transfer are skipped. After a drop the
// affected rectangles stay stale until a later complete frame has repainted them. The frame of a
// new activity is retried once at the next poll, then on the tick.
//
// Poll cadence: one poll sends one strip of up to 4 KiB, so the poll interval bounds the speed.
// After show() with a new activity poll every 2 ms until its frame is complete, otherwise at
// least every 5 ms. With a sink that finishes each strip before the next poll, this gives at
// 296 x 240:
// - A new activity completes within 50 ms, also when caption and badge change with it. It takes
//   one poll more than its strips: 14 strips at most for the eyes, 22 with caption and badge.
//   A transit line that changes in the same frame makes it 26 and needs a poll every 1 ms.
// - Speech draws 12 or 13 frames in every second.
// The first frame and the one after resume() take 40 strips. An activity that arrives during the
// frame of another new activity waits for that frame.
class EyesDisplay {
  public:
    EyesDisplay(hal::Display &port, const hal::MonotonicClock &clock, StripPool &pool,
                const EyesConfig &config) noexcept;
    EyesDisplay(const EyesDisplay &) = delete;
    EyesDisplay &operator=(const EyesDisplay &) = delete;
    ~EyesDisplay() { MIKROBI_INVARIANT(drained()); }

    // Constant work, no drawing. Returns invalid for an unsupported configuration.
    hal::Status show(const VisibleState &state) noexcept;
    // Any number of times between two frames. The next one on the tick shows it.
    void sound(std::uint8_t loudness) noexcept { eyes_.sound(loudness, clock_.now()); }
    // Another look from the next frame on, which repaints everything. The same one does nothing.
    void dress(const Style &style) noexcept;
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
    // The oldest activity change that no complete frame shows, the one in the frame in progress
    // and the first one after that frame began.
    std::optional<hal::MonotonicTime> unseen_since_{};
    std::optional<hal::MonotonicTime> frame_since_{};
    std::optional<hal::MonotonicTime> next_since_{};
    bool urgent_{true}; // Draw at the next poll instead of the next tick.
    bool frame_urgent_{};
    bool retried_{}; // The early retry for the latest activity is used up.
    bool paused_{};
    bool dressed_{}; // A new style that no frame has drawn yet.
    EyesFeedback feedback_{};
};

} // namespace mikrobi::ui
#endif
