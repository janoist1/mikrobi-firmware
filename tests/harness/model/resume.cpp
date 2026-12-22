#include "resume.hpp"

#include <tuple>

namespace harness {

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

ResumeState Resume::step(Link event, Port &port) {
    using C = Connection;
    using L = Link;
    auto &s = state;
    auto &p = s.phase;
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
    if (event == L::boundary) {
        age_ms += 60000;
    }
    if (event == L::expire) {
        age_ms += 60001;
    }
    return s;
}
} // namespace harness
