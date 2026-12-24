#ifndef MIKROBI_APP_EYES_FACE_HPP
#define MIKROBI_APP_EYES_FACE_HPP

#include "mikrobi/app/face.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/ui/eyes_display.hpp"

namespace mikrobi::app {

// The only class that knows the eyes (FW-025). The display port has to
// map the same strip slots under `pool_id`. Poll at least every 5 ms, and every 2 ms after a new
// expression.
class EyesFace final : public Face {
  public:
    static constexpr std::uint16_t pool_id = 1;
    EyesFace(hal::Display &display, const hal::MonotonicClock &clock, ui::StripPool &pool,
             ui::Geometry size, std::uint32_t seed) noexcept
        : eyes_(display, clock, pool, ui::EyesConfig{size, pool_id, {}, seed}) {}

    void show(Expression expression, std::string_view caption) noexcept override;
    // What the robot says about itself, small and beside the eyes.
    struct Notice {
        std::string_view caption{}; // Both borrowed for the call.
        std::string_view line{};
        ui::Battery battery{ui::Battery::hidden};
        std::uint8_t battery_percent{};
    };
    void show(Expression expression, const Notice &notice) noexcept;
    // Draws nothing until `wake`, which repaints everything. The latest `show` counts.
    void sleep() noexcept { eyes_.pause(); }
    void wake() noexcept { eyes_.resume(); }
    void sound(std::uint8_t loudness) noexcept override { eyes_.sound(loudness); }
    void dress(const ui::Style &style) noexcept override { eyes_.dress(style); }
    void poll() noexcept override { eyes_.poll(); }
    bool close() noexcept override;
    const ui::EyesFeedback &feedback() const noexcept { return eyes_.feedback(); }

  private:
    void show(const ui::VisibleState &state) noexcept;

    ui::EyesDisplay eyes_;
};

} // namespace mikrobi::app

#endif
