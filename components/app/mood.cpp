#include "mikrobi/app/mood.hpp"

namespace mikrobi::app {
using session::Phase;

namespace {
constexpr std::uint64_t lost_shown_us = 1'000'000;

Expression expression_of(const session::State &state, bool denied) noexcept {
    if (!state.online) {
        return denied ? Expression::error : Expression::sleeping;
    }
    switch (state.phase) {
    case Phase::queued:
    case Phase::reserved:
        return Expression::attention;
    case Phase::capture:
        return Expression::listening;
    case Phase::thinking:
    case Phase::reply:
        return Expression::thinking;
    case Phase::buffering:
        return Expression::buffering;
    case Phase::playing:
    case Phase::draining:
        return Expression::speaking;
    default:
        return Expression::neutral;
    }
}
} // namespace

// Nobody hears about lost speech from the server, so the eyes show it until something new starts.
Expression Mood::read(const Link &link, std::uint64_t now_us) noexcept {
    if (link.counts().speech_lost != lost_seen_) {
        lost_seen_ = link.counts().speech_lost;
        lost_until_us_ = now_us + lost_shown_us;
    }
    const auto phase = link.state().phase;
    const bool lost = now_us < lost_until_us_ && (phase == Phase::idle || phase == Phase::waiting);
    return lost ? Expression::error : expression_of(link.state(), link.denied());
}

} // namespace mikrobi::app
