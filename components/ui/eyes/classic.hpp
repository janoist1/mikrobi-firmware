#ifndef MIKROBI_UI_EYES_CLASSIC_HPP
#define MIKROBI_UI_EYES_CLASSIC_HPP

#include "mikrobi/ui/look.hpp"
#include "mikrobi/ui/scene.hpp"

#include <cstddef>
#include <cstdint>

// What poses and effects of the classic eyes share.
namespace mikrobi::ui {

// The activities, then the emotions. The two neutral emotions are the plain activities.
inline constexpr std::size_t classic_looks = 8 + emotion_count;
constexpr std::size_t look_of(Activity activity) noexcept {
    return static_cast<std::size_t>(activity);
}
constexpr std::size_t look_of(Emotion emotion) noexcept {
    return 8 + static_cast<std::size_t>(emotion);
}

// A rise from `from` to `peak` and a fall to `end`, 0 to 256.
int pulse(int at, int from, int peak, int end) noexcept;
// The jump of somebody who is startled: down a little, up by 256, and settled after 0.7 s.
int startle(std::uint64_t elapsed) noexcept;

// Draws in the measures of the 296 x 240 panel, scaled to any other. Lengths are 1/16 pixel.
class Stage {
  public:
    Stage(Scene &scene, const Layout &layout) noexcept;

    struct Form {
        Kind kind{};
        int x{}, y{}; // Of the center.
        int width{}, height{};
        std::uint16_t color{};
        int radius{}; // Of the corners or the stroke.
        int turn{};
        int upper{}, tilt{}, lower{};
    };
    // Relative to the middle between the eyes. Cut off at the edge of the region.
    void face(Region region, const Form &form) noexcept;
    // Into the regions of both eyes, for what lies between them or passes.
    void across(const Form &form) noexcept {
        face(left_eye, form);
        face(right_eye, form);
    }
    // Relative to the middle of the margin and to the height of the eyes.
    void margin(Region region, const Form &form) noexcept;

  private:
    void put(Region region, int x, int y, const Form &form) noexcept;

    Scene &scene_;
    const Layout &layout_;
    int unit_; // One pixel of the design, in 1/256.
};

// The effects around the eyes. `brightness` is a share.
void draw_effects(Stage &stage, std::size_t look, std::uint16_t color, int brightness,
                  std::uint64_t elapsed) noexcept;

} // namespace mikrobi::ui
#endif
