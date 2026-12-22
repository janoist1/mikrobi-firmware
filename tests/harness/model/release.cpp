#include "release.hpp"

#include <tuple>

namespace harness {
using U = Update;
using S = Stage;

bool ReleaseState::operator==(const ReleaseState &other) const {
    return std::tie(phase, outcome, high, last, attempts, confirmed, running, selected, valid) ==
           std::tie(other.phase, other.outcome, other.high, other.last, other.attempts,
                    other.confirmed, other.running, other.selected, other.valid);
}

bool ReleaseState::invariant() const {
    const bool trial = phase == S::pending_boot;
    return high >= last && (phase == S::idle || high > last) && attempts <= 3 &&
           (attempts != 3 || outcome == Outcome::failed) && (!valid || trial) && confirmed <= 1 &&
           running == (trial ? 1 - confirmed : confirmed) &&
           selected == (trial || phase == S::selected ? 1 - confirmed : confirmed);
}

Request Release::generate(Draws &random) const {
    constexpr U progress[] = {U::offer, U::download, U::verified, U::select, U::reset, U::healthy};
    auto action = progress[static_cast<unsigned>(state.phase)];
    if (random.below(2) == 0) {
        action = static_cast<U>(random.below(static_cast<unsigned>(U::count)));
    }
    const auto id = state.high < 0 ? 0U : static_cast<unsigned>(state.high);
    const auto choice = random.below(4);
    return {action,
            choice == 0 && id ? id - 1
            : choice == 1     ? id
                              : id + 1,
            29999 + random.below(3)};
}

void Release::conclude(Outcome outcome, Port &port) {
    auto &s = state;
    if (outcome == Outcome::confirmed) {
        s.confirmed = s.running;
    }
    s.selected = s.running = s.confirmed;
    s.last = s.high;
    s.outcome = outcome;
    s.valid = false;
    s.phase = S::idle;
    port({Effect::persist, static_cast<unsigned>(s.last), static_cast<unsigned>(outcome)});
}

ReleaseState Release::step(Request event, Port &port) {
    auto &s = state;
    const auto a =
        (event.action == U::healthy || event.action == U::mark_valid) && event.elapsed_ms > 30000
            ? U::timeout
            : event.action;
    if ((a == U::offer || a == U::installed || a == U::incompatible) && s.phase == S::idle &&
        event.selection > s.last && event.selection >= s.high) {
        if (event.selection > s.high) {
            s.high = event.selection;
            s.attempts = 0;
        }
        if (a != U::incompatible) {
            if (a == U::installed) {
                conclude(Outcome::confirmed, port);
            } else {
                s.phase = S::offered;
            }
        }
    } else if (a == U::withdraw && s.phase < S::selected) {
        s.phase = S::idle;
    } else if (s.phase == S::offered && a == U::download) {
        port({Effect::stage, 1 - s.confirmed});
        s.phase = S::downloading;
    } else if (s.phase == S::downloading) {
        if (a == U::verified) {
            s.phase = S::verified;
        }
        if (a == U::bad || a == U::reset) {
            s.phase = S::offered;
            if (++s.attempts == 3) {
                conclude(Outcome::failed, port);
            }
        }
    } else if (s.phase == S::verified && a == U::select) {
        s.phase = S::selected;
        s.selected = 1 - s.confirmed;
        port({Effect::select, s.selected});
    } else if (s.phase == S::selected || s.phase == S::pending_boot) {
        boot(a, port);
    }
    return s;
}

void Release::boot(U action, Port &port) {
    auto &s = state;
    if (action == U::previous) {
        conclude(Outcome::rolled_back, port);
    } else if (s.phase == S::selected) {
        if (action == U::reset) {
            s.phase = S::pending_boot;
            s.running = s.selected;
        }
    } else if (action == U::mark_valid || action == U::healthy) {
        if (!s.valid) {
            port({Effect::valid, s.running});
        }
        s.valid = true;
        if (action == U::healthy) {
            conclude(Outcome::confirmed, port);
        }
    } else if (action == U::reset || action == U::failure || action == U::timeout) {
        conclude(s.valid ? Outcome::confirmed : Outcome::rolled_back, port);
    }
}
} // namespace harness
