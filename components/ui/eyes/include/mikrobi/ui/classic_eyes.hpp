#ifndef MIKROBI_UI_CLASSIC_EYES_HPP
#define MIKROBI_UI_CLASSIC_EYES_HPP

#include "mikrobi/hal/types.hpp"
#include "mikrobi/ui/look.hpp"
#include "mikrobi/ui/scene.hpp"

#include <array>
#include <cstdint>

namespace mikrobi::ui {

// One classic eye at one moment. Lengths are 1/16 pixel of the 296 x 240 panel, shares 1/256 and
// turns 1/1024. The position is relative to the resting place of this eye.
struct ClassicEye {
    Kind form{Kind::eye};
    int width{}, height{};
    int radius{}; // Of the corners, or the width of a stroke.
    int x{}, y{};
    int upper{}, lower{}; // Lids, as a share of the height.
    int slant{};          // Of the upper lid. Positive lowers the inner corner.
    int turn{};
    int scale{256};
    int shine{256};
    int closed{}; // By a blink or a change of form.
};

// The eyes of the first firmware, with a pose and small motions for each emotion and with effects
// around them. Ported from the owner's own engine, see `t25s-eyes` in the provenance.
class ClassicEyes {
  public:
    using Pair = std::array<ClassicEye, 2>;

    explicit ClassicEyes(std::uint32_t seed) noexcept;
    // Every change restarts the entrance of a look. Blinks and glances go on with the activity.
    void update(Activity activity, Emotion emotion, hal::MonotonicTime now) noexcept;
    // Eyes and effects. `voice` lifts the eyes a little, 0 to 255.
    void draw(Scene &scene, const Layout &layout, std::uint16_t color, int voice,
              hal::MonotonicTime now) const noexcept;

  private:
    Pair eyes(hal::MonotonicTime now) const noexcept;

    std::uint32_t seed_;
    std::uint8_t look_{}; // Row of the table.
    Activity activity_{Activity::neutral};
    hal::MonotonicTime activity_since_{};
    hal::MonotonicTime look_since_{};
    Pair from_{}; // The picture at that moment. The new look grows out of it.
};

} // namespace mikrobi::ui
#endif
