#include "mikrobi/app/eyes_face.hpp"

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::app {
namespace {
ui::Activity activity_of(Expression expression) noexcept {
    switch (expression) {
    case Expression::attention:
        return ui::Activity::attention;
    case Expression::listening:
        return ui::Activity::listening;
    case Expression::thinking:
        return ui::Activity::thinking;
    case Expression::buffering:
        return ui::Activity::buffering;
    case Expression::speaking:
        return ui::Activity::speaking;
    case Expression::sleeping:
        return ui::Activity::sleeping;
    case Expression::error:
        return ui::Activity::error;
    default:
        return ui::Activity::neutral;
    }
}

template <typename Kind> Kind kind(const tools::Tuning &tuning, tools::Knob knob) noexcept {
    return tuning.wanted(knob) == number(Kind::classic) ? Kind::classic : Kind::modern;
}
} // namespace

void dress(Face &face, tools::Tuning &tuning) noexcept {
    using tools::Knob;
    if (tuning.settled(Knob::eyes) && tuning.settled(Knob::mouth) && tuning.settled(Knob::colors)) {
        return;
    }
    const ui::Style style{kind<ui::EyeStyle>(tuning, Knob::eyes),
                          kind<ui::MouthStyle>(tuning, Knob::mouth),
                          kind<ui::Palette>(tuning, Knob::colors)};
    face.dress(style);
    tuning.took(Knob::eyes, number(style.eyes));
    tuning.took(Knob::mouth, number(style.mouth));
    tuning.took(Knob::colors, number(style.colors));
}

void EyesFace::show(Expression expression, std::string_view caption) noexcept {
    ui::VisibleState state;
    state.activity = activity_of(expression);
    state.caption = caption;
    show(state);
}

void EyesFace::show(Expression expression, const Notice &notice) noexcept {
    ui::VisibleState state;
    state.activity = activity_of(expression);
    state.caption = notice.caption;
    state.transit = notice.line;
    state.battery = notice.battery;
    state.battery_percent = notice.battery_percent;
    show(state);
}

void EyesFace::show(const ui::VisibleState &state) noexcept {
    [[maybe_unused]] const auto status = eyes_.show(state);
    MIKROBI_ENSURE(status == hal::Status::ok); // Only an unsupported panel size is refused.
}

bool EyesFace::close() noexcept {
    eyes_.pause();
    return eyes_.drained();
}

} // namespace mikrobi::app
