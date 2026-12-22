#include "release.hpp"

#include <tuple>

namespace harness {
using U = Update;
using S = Stage;

std::ostream &operator<<(std::ostream &out, const Request &e) {
    constexpr const char *names[] = {
        "offer",         "replace",        "withdraw", "download", "unsafe", "finish",
        "stall",         "artifact-error", "select",   "busy",     "reset",  "boot-candidate",
        "boot-previous", "mark-valid",     "healthy",  "timeout",  "fail",   "server-down"};
    return out << names[static_cast<unsigned>(e.action)] << "(selection=" << e.selection
               << " elapsed=" << e.elapsed_ms << " check=" << static_cast<unsigned>(e.check)
               << " cut=" << e.cut_after_persist << ")";
}
std::ostream &operator<<(std::ostream &out, const ReleaseState &s) {
    constexpr const char *names[] = {"idle",     "offered",  "downloading",
                                     "verified", "selected", "pending-boot"};
    return out << names[static_cast<unsigned>(s.phase)]
               << "(outcome=" << static_cast<unsigned>(s.outcome) << " high=" << s.high
               << " last=" << s.last << " attempts=" << s.attempts << " confirmed=" << s.confirmed
               << " running=" << s.running << " selected=" << s.selected << " valid=" << s.valid
               << ")";
}

bool ReleaseState::operator==(const ReleaseState &other) const {
    return std::tie(phase, outcome, high, last, attempts, confirmed, running, selected, valid) ==
           std::tie(other.phase, other.outcome, other.high, other.last, other.attempts,
                    other.confirmed, other.running, other.selected, other.valid);
}

bool ReleaseState::invariant() const {
    const bool trial = phase == S::pending_boot;
    return high >= last && (phase == S::idle || high > last) && attempts <= 3 &&
           (attempts != 3 || outcome == Outcome::failed) && (!valid || trial) && confirmed <= 1 &&
           running == (trial ? 1 - confirmed : confirmed) && selected <= 1 &&
           (phase == S::selected || selected == running);
}

Request Release::generate(Draws &random) const {
    constexpr U progress[] = {U::offer, U::download, U::finish, U::select, U::reset, U::healthy};
    auto action = progress[static_cast<unsigned>(state.phase)];
    if (random.below(2) == 0) {
        action = static_cast<U>(random.below(static_cast<unsigned>(U::count)));
    }
    // R4: an unmarked trial reset is U::reset. boot_candidate in this
    // phase specifically exercises recovery after the validity mark.
    if (action == U::boot_candidate && state.phase == S::pending_boot && !state.valid) {
        action = U::reset;
    }
    const auto id = state.high < 0 ? 0U : static_cast<unsigned>(state.high);
    const auto choice = random.below(4);
    CheckResult check = CheckResult::good;
    if (action == U::offer && random.below(4) == 0) {
        check = random.below(2) ? CheckResult::installed : CheckResult::incompatible;
    }
    if (action == U::finish && random.below(3) == 0) {
        check = CheckResult::bad;
    }
    return {action,
            choice == 0 && id ? id - 1
            : choice == 1     ? id
                              : id + 1,
            29999 + random.below(3), check, action == U::select && random.below(4) == 0};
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

ReleaseState Release::step(const Request &event, Port &port) {
    auto &s = state;
    const auto a = s.phase == S::pending_boot &&
                           (event.action == U::healthy || event.action == U::mark_valid) &&
                           event.elapsed_ms > 30000
                       ? U::timeout
                       : event.action;
    if (a == U::offer && s.phase == S::idle && event.selection > s.last &&
        event.selection >= s.high) {
        if (event.selection > s.high) {
            s.high = event.selection;
            s.attempts = 0;
        }
        if (event.check != CheckResult::incompatible) {
            if (event.check == CheckResult::installed) {
                conclude(Outcome::confirmed, port);
            } else {
                s.phase = S::offered;
            }
        }
    } else if ((a == U::withdraw || a == U::replace) && s.phase < S::selected) {
        s.phase = S::idle;
    } else if (s.phase == S::offered && a == U::download) {
        port({Effect::stage, 1 - s.confirmed});
        s.phase = S::downloading;
    } else if (s.phase == S::downloading) {
        if (a == U::finish && event.check == CheckResult::good) {
            s.phase = S::verified;
        } else if (a == U::finish || a == U::reset || a == U::timeout || a == U::stall ||
                   a == U::artifact_error) {
            s.phase = S::offered;
            if (++s.attempts == 3) {
                conclude(Outcome::failed, port);
            }
        }
    } else if (s.phase == S::verified && a == U::select) {
        s.phase = S::selected;
        port({Effect::persist, static_cast<unsigned>(s.high), selected_mark});
        if (!event.cut_after_persist) {
            s.selected = 1 - s.confirmed;
            port({Effect::select, s.selected});
        }
    } else if (s.phase == S::selected || s.phase == S::pending_boot) {
        boot(a, port);
    }
    return s;
}

void Release::boot(U action, Port &port) {
    auto &s = state;
    if (action == U::boot_previous ||
        (s.phase == S::selected && action == U::reset && s.selected == s.confirmed)) {
        conclude(Outcome::rolled_back, port);
    } else if (s.phase == S::selected) {
        if ((action == U::reset || action == U::boot_candidate) && s.selected != s.confirmed) {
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
    } else if (action == U::reset || (action == U::boot_candidate && s.valid) ||
               action == U::fail || action == U::timeout) {
        conclude(s.valid ? Outcome::confirmed : Outcome::rolled_back, port);
    }
}
} // namespace harness
