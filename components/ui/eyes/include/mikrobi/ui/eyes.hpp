#ifndef MIKROBI_UI_EYES_HPP
#define MIKROBI_UI_EYES_HPP

#include "mikrobi/hal/types.hpp"
#include "mikrobi/ui/scene.hpp"

#include <cstdint>
#include <string_view>

namespace mikrobi::ui {

enum class Activity : std::uint8_t {
    neutral,
    attention, // A wake or button press was accepted and capture is not confirmed yet.
    listening,
    thinking,
    buffering,
    speaking,
    sleeping,
    error,
};

enum class Emotion : std::uint8_t {
    neutral,
    happy,
    laughing,
    sad,
    angry,
    surprised,
    loving,
    winking,
    confused,
    relaxed,
};

// The small battery in the corner, in the place of the job badge.
enum class Battery : std::uint8_t { hidden, normal, low, external };

// Resolve a wire emotion identifier. An unknown one is neutral.
Emotion emotion_named(std::string_view name) noexcept;

// Everything visible at one moment. The composition maps session state and due cues to it.
// The emotion shows while neutral or speaking. Other activities have a fixed expression.
struct VisibleState {
    Activity activity{Activity::neutral};
    Emotion emotion{Emotion::neutral};
    std::uint8_t jobs{}; // Background tasks. Zero hides the badge.
    std::string_view caption{};
    std::string_view transit{};       // The owner of the information line expires it.
    Battery battery{Battery::hidden}; // Only without jobs.
    std::uint8_t battery_percent{};
};

// Eye geometry in 1/256 of its region or, for gaze, of the free space around the eye.
struct Pose {
    int width{};
    int height{};
    int radius{};
    int gaze_x{};
    int gaze_y{};
    int lid{};   // Upper lid, share of the eye height.
    int slant{}; // Lid tilt. Positive lowers the inner corners.
    int cheek{}; // Raised lower lid.
    int skew{};  // Extra closing of the right eye.
};

// Pure animation: a scene depends only on the updates, the sound, their times, the seed and `now`.
// Integer math throughout, so every target computes the same scene.
class Eyes {
  public:
    // Requires a supported geometry.
    Eyes(Geometry size, std::uint32_t seed) noexcept;

    // Copies the text. Repeating a state restarts nothing. True when the activity changed.
    // The pose eases into the new one. Glances, sweeps and blinks belong to an activity and
    // restart with it, so only a change of emotion alone is free of jumps.
    bool update(const VisibleState &state, hal::MonotonicTime now) noexcept;
    // The loudness of the speech from now on, 0 to 255. Zero is a pause. The mouth opens at once
    // and closes over `close_ms`, so a peak between two frames still shows and nothing flickers.
    void sound(std::uint8_t loudness, hal::MonotonicTime now) noexcept;
    static constexpr std::uint64_t close_ms = 160;
    // A time before the last update shows that update at its start.
    Scene scene(hal::MonotonicTime now) const noexcept;
    const Layout &layout() const noexcept { return layout_; }

  private:
    Pose pose(hal::MonotonicTime now) const noexcept;
    Pose animated(hal::MonotonicTime now) const noexcept;
    void draw_eye(Layer &layer, Rect region, const Pose &face, bool right) const noexcept;
    void draw_mark(Layer &layer, std::uint64_t elapsed_ms) const noexcept;
    int falling(hal::MonotonicTime now) const noexcept;
    void draw_mouth(Layer &layer, int open) const noexcept;
    void draw_battery(Layer &layer) const noexcept;
    void draw_caption(Layer &layer, hal::MonotonicTime now) const noexcept;
    std::uint16_t color() const noexcept;

    Layout layout_;
    std::uint32_t seed_;
    Activity activity_{Activity::neutral};
    Emotion emotion_{Emotion::neutral};
    std::uint8_t jobs_{};
    Battery battery_{Battery::hidden};
    std::uint8_t battery_percent_{};
    Text caption_{};
    Text transit_{};
    hal::MonotonicTime activity_since_{};
    hal::MonotonicTime pose_since_{};
    hal::MonotonicTime caption_since_{};
    Pose from_{};
    std::uint8_t loudness_{};
    std::uint8_t peak_{}; // The mouth closes from here.
    hal::MonotonicTime peak_since_{};
};

} // namespace mikrobi::ui
#endif
