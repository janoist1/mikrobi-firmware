#ifndef MIKROBI_UI_MODERN_EYES_HPP
#define MIKROBI_UI_MODERN_EYES_HPP

#include "mikrobi/hal/types.hpp"
#include "mikrobi/ui/look.hpp"
#include "mikrobi/ui/scene.hpp"

#include <cstdint>

namespace mikrobi::ui {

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

// Ten poses for all emotions. Glances, sweeps and blinks restart with an activity.
class ModernEyes {
  public:
    explicit ModernEyes(std::uint32_t seed) noexcept : seed_(seed) {}
    void update(Activity activity, Emotion emotion, hal::MonotonicTime now) noexcept;
    // Both eyes, and the mark of the activity except while speaking.
    void draw(Scene &scene, const Layout &layout, std::uint16_t color,
              hal::MonotonicTime now) const noexcept;

  private:
    Pose pose(hal::MonotonicTime now) const noexcept;
    Pose animated(hal::MonotonicTime now) const noexcept;
    static void draw_eye(Layer &layer, Rect region, const Pose &face, bool right, int least,
                         std::uint16_t color) noexcept;
    void draw_mark(Layer &layer, const Layout &layout, std::uint16_t tint,
                   std::uint64_t elapsed) const noexcept;

    std::uint32_t seed_;
    Activity activity_{Activity::neutral};
    Emotion emotion_{Emotion::neutral};
    hal::MonotonicTime activity_since_{};
    hal::MonotonicTime pose_since_{};
    Pose from_{150, 200, 190, 0, 0, 0, 0, 0, 0}; // Neutral.
};

} // namespace mikrobi::ui
#endif
