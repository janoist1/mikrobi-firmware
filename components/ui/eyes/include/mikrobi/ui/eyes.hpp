#ifndef MIKROBI_UI_EYES_HPP
#define MIKROBI_UI_EYES_HPP

#include "mikrobi/hal/types.hpp"
#include "mikrobi/ui/classic_eyes.hpp"
#include "mikrobi/ui/look.hpp"
#include "mikrobi/ui/modern_eyes.hpp"
#include "mikrobi/ui/scene.hpp"

#include <cstdint>
#include <string_view>

namespace mikrobi::ui {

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

// Pure animation: a scene depends only on the updates, the sound, their times, the seed and `now`.
// Integer math throughout, so every target computes the same scene.
class Eyes {
  public:
    // Requires a supported geometry.
    Eyes(Geometry size, std::uint32_t seed, const Style &style = {}) noexcept;

    // Changes only the looks. Animation, voice and text go on.
    void dress(const Style &style) noexcept { style_ = style; }
    const Style &style() const noexcept { return style_; }

    // Copies the text. Repeating a state restarts nothing. True when the activity changed.
    // The pose eases into the new one.
    bool update(const VisibleState &state, hal::MonotonicTime now) noexcept;
    // The loudness of the speech from now on, 0 to 255. Zero is a pause. The mouth opens at once
    // and closes over `close_ms`, so a peak between two frames still shows and nothing flickers.
    void sound(std::uint8_t loudness, hal::MonotonicTime now) noexcept;
    static constexpr std::uint64_t close_ms = 160;
    // A time before the last update shows that update at its start.
    void draw(Scene &scene, hal::MonotonicTime now) const noexcept;
    // The same by value. A scene has several KiB, so nothing with a small stack may use this.
    Scene scene(hal::MonotonicTime now) const noexcept {
        Scene result{};
        draw(result, now);
        return result;
    }
    const Layout &layout() const noexcept { return layout_; }

  private:
    int falling(hal::MonotonicTime now) const noexcept;
    void draw_classic_mouth(Layer &layer, int open) const noexcept;
    void draw_modern_mouth(Layer &layer, int open) const noexcept;
    void draw_battery(Layer &layer) const noexcept;
    void draw_caption(Layer &layer, hal::MonotonicTime now) const noexcept;
    std::uint16_t color() const noexcept;

    Layout layout_;
    Style style_;
    ClassicEyes classic_; // Both follow every change, so a new style starts in the middle of it.
    ModernEyes modern_;
    Activity activity_{Activity::neutral};
    Emotion emotion_{Emotion::neutral};
    std::uint8_t jobs_{};
    Battery battery_{Battery::hidden};
    std::uint8_t battery_percent_{};
    Text caption_{};
    Text transit_{};
    hal::MonotonicTime caption_since_{};
    std::uint8_t loudness_{};
    std::uint8_t peak_{}; // The mouth closes from here.
    hal::MonotonicTime peak_since_{};
};

} // namespace mikrobi::ui
#endif
