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
} // namespace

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
