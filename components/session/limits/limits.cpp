#include "mikrobi/session/limits.hpp"

namespace mikrobi::session {

bool Limits::Wait::operator==(const Wait &other) const noexcept {
    return limit_us == other.limit_us && generation == other.generation && turn == other.turn &&
           stream == other.stream;
}

Limits::Wait Limits::wait_of(const State &state) noexcept {
    switch (state.phase) {
    case Phase::idle:
    case Phase::waiting: // Turn limits the settlement of a cancel itself.
        return {};
    case Phase::capture:
        return {capture_us, state.generation, state.turn, state.upload};
    case Phase::playing:
    case Phase::draining:
        return {stream_us, state.generation, state.turn, state.playback};
    default: // Queued until buffering. A reply that opens and never sounds gets no new period.
        return {reply_us, state.generation, state.turn, 0};
    }
}

bool Limits::expired(const State &state, Clock now) noexcept {
    const auto wait = wait_of(state);
    if (!(wait == wait_)) {
        wait_ = wait;
        since_us_ = now;
    }
    return wait.limit_us != 0 && now - since_us_ >= wait.limit_us;
}

std::optional<Clock> Limits::next_deadline() const noexcept {
    return wait_.limit_us ? std::optional<Clock>(since_us_ + wait_.limit_us) : std::nullopt;
}

} // namespace mikrobi::session
