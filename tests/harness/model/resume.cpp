#include "resume.hpp"

#include <tuple>

namespace harness {

std::ostream &operator<<(std::ostream &out, Link e) {
    constexpr const char *names[] = {"connect",  "accept", "fresh",    "foreign",  "lose_ack",
                                     "open",     "finish", "cancel",   "ack",      "loss",
                                     "tick",     "almost", "deadline", "boundary", "expire",
                                     "callback", "pump"};
    return out << names[static_cast<unsigned>(e)];
}

std::ostream &operator<<(std::ostream &out, const ResumeState &s) {
    constexpr const char *names[] = {"closed", "negotiating", "ready", "active", "cancelling"};
    return out << names[static_cast<unsigned>(s.phase)] << "(sid=" << s.sid
               << " settled=" << s.settled << " context=" << static_cast<unsigned>(s.context)
               << ")";
}

unsigned advance_ms(Link e) {
    switch (e) {
    case Link::tick:
        return 1;
    case Link::almost:
        return 999;
    case Link::deadline:
        return 1000;
    case Link::boundary:
        return 60000;
    case Link::expire:
        return 60001;
    default:
        return 0;
    }
}

bool ResumeState::operator==(const ResumeState &other) const {
    return std::tie(phase, context, sid, settled) ==
           std::tie(other.phase, other.context, other.sid, other.settled);
}

bool ResumeState::invariant() const {
    return sid != 0 || ((phase == Connection::closed || phase == Connection::negotiating) &&
                        settled == 0 && context == Context::fresh);
}

Link Resume::generate(Draws &random) const {
    constexpr Link progress[] = {Link::connect, Link::accept, Link::open, Link::finish, Link::ack};
    if (random.below(2) == 0) {
        return progress[static_cast<unsigned>(state.phase)];
    }
    return static_cast<Link>(random.below(static_cast<unsigned>(Link::count)));
}

ResumeState Resume::step(HelloAck ack, Port &port) {
    const bool resume = ack.offered && ack.selected;
    if (ack.sid == ack.offered || resume == (ack.context == Context::fresh)) {
        port({Effect::close, 1002});
        state.phase = Connection::closed;
    } else {
        issued = ack.sid;
        state = {Connection::ready, ack.context, issued, 0};
    }
    return state;
}

ResumeState Resume::step(Link event, Port &port) {
    using C = Connection;
    using L = Link;
    auto &s = state;
    auto &p = s.phase;
    if (const auto delta = advance_ms(event)) {
        if (p == C::cancelling) {
            wait_ms += delta;
            if (wait_ms >= 1000) {
                port({Effect::close});
                p = C::closed;
                age_ms = wait_ms - 1000;
            }
        } else if (p == C::closed || p == C::negotiating) {
            age_ms += delta;
        }
        return s;
    }
    if (p == C::closed && event == L::connect) {
        port({Effect::hello, s.sid, s.settled});
        p = C::negotiating;
    } else if (p == C::negotiating &&
               (event == L::accept || event == L::fresh || event == L::foreign)) {
        const auto result = (!s.sid || event == L::fresh)             ? Context::fresh
                            : (event == L::foreign || age_ms > 60000) ? Context::expired
                                                                      : Context::resumed;
        s = {C::ready, result, ++issued, 0};
    } else if (p == C::negotiating && event == L::lose_ack) {
        ++issued;
        p = C::closed;
    } else if (p == C::ready && event == L::open) {
        port({Effect::open, s.settled + 1, 2 * s.settled + 1});
        p = C::active;
    } else if (p == C::active && event == L::cancel) {
        port({Effect::fence, s.settled + 1});
        port({Effect::cancel, s.settled + 1});
        p = C::cancelling;
        wait_ms = 0;
    } else if ((event == L::ack && p == C::active) ||
               ((event == L::ack || event == L::finish) && p == C::ready && !s.settled)) {
        if (p == C::active) {
            port({Effect::fence, s.settled + 1});
        }
        port({Effect::close, 1002});
        p = C::closed;
        age_ms = 0;
    } else if ((p == C::active && event == L::finish) || (p == C::cancelling && event == L::ack)) {
        ++s.settled;
        p = C::ready;
    } else if (event == L::loss && p != C::closed) {
        if (p == C::active) {
            port({Effect::fence, s.settled + 1});
        }
        if (p != C::negotiating) {
            age_ms = 0;
        }
        p = C::closed;
    }
    return s;
}
} // namespace harness
