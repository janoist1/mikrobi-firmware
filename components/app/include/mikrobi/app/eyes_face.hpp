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
    void poll() noexcept override { eyes_.poll(); }
    bool close() noexcept override;
    const ui::EyesFeedback &feedback() const noexcept { return eyes_.feedback(); }

  private:
    ui::EyesDisplay eyes_;
};

} // namespace mikrobi::app

#endif
