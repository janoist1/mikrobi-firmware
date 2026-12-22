#include "subjects.hpp"
#include <algorithm>
#include <iterator>

namespace harness {
using A = Action;
using P = Phase;

void TurnDevice::stop(bool local, Port &port) {
    auto &s = view;
    if (s.phase == P::queued && local) {
        s.phase = P::idle;
        return;
    }
    if (s.phase != P::idle && s.phase != P::queued && s.phase != P::waiting) {
        retired = s.phase;
        if (fault != Fault::skip_fence) {
            port({Effect::fence, s.turn});
        }
        if (fault == Fault::late_write) {
            delay = 2;
        }
        s.phase = local ? P::waiting : P::idle;
        if (local) {
            port({Effect::cancel, s.turn});
        }
    }
    if (!local && s.turn && !s.acknowledged) {
        port({Effect::cancelled, s.turn, latest});
        if (fault == Fault::duplicate_ack) {
            port({Effect::cancelled, s.turn, latest});
        }
        s.acknowledged = true;
    }
}

void TurnDevice::dispatch(const Input &e, Port &port) {
    const auto &s = view;
    if (s.turn != e.turn || e.sid != s.sid) {
        return;
    }
    if (s.phase == P::capture && s.token == e.token && e.stream == s.turn * 2 - 1) {
        port({Effect::upload, e.turn, e.stream});
    }
    if ((s.phase == P::playing || s.phase == P::draining) &&
        (e.stream == latest || fault == Fault::stale_stream)) {
        port({Effect::play, e.turn, e.stream});
    }
}

TurnState TurnDevice::step(const Input &e, Port &port) {
    auto &s = view;
    if (s.phase == P::closed) {
        if (e.action == A::reconnect) {
            s.phase = P::idle;
            s.turn = s.playback = 0;
            s.answered = s.acknowledged = false;
            ++s.sid;
        }
        return s;
    }
    switch (e.action) {
    case A::start:
        if (s.phase == P::idle) {
            s.phase = P::queued;
            ++s.token;
        }
        break;
    case A::commit:
        if (s.phase == P::queued) {
            latest = 0;
            s = {P::capture, s.turn + 1, s.playback, s.token, s.sid};
            port({Effect::open, s.turn, s.turn * 2 - 1});
        }
        break;
    case A::abort:
    case A::peer_cancel:
        stop(e.action == A::abort, port);
        break;
    case A::callback:
        dispatch(e, port);
        break;
    case A::pump:
        if (delay && --delay == 0) {
            port({Effect::upload, s.turn});
        }
        break;
    default:
        control(e.action, port);
        break;
    }
    return s;
}

void TurnDevice::control(A action, Port &port) {
    auto &s = view;
    // During crossing only the remote view of the old phase advances.
    auto &remote = s.phase == P::waiting ? retired : s.phase;
    switch (action) {
    case A::blocked_abort:
    case A::ack:
        if (s.phase != P::idle && s.phase != P::queued && s.phase != P::waiting) {
            port({Effect::fence, s.turn});
            port({Effect::close});
            s.phase = P::closed;
            break;
        }
        if (action == A::blocked_abort) {
            break;
        }
        if (s.phase == P::waiting) {
            s.phase = P::idle;
        }
        break;
    case A::timeout:
        if (s.phase == P::waiting) {
            s.phase = P::closed;
            port({Effect::close});
        }
        break;
    case A::answer:
    case A::filler:
        if (remote == P::reply && !s.answered) {
            s.playback += 2;
            if (s.phase == P::waiting) {
                retired = P::idle;
            } else {
                latest = s.playback;
                s.phase = P::playing;
                s.answered = action == A::answer;
            }
        }
        break;
    default:
        advance(action, remote);
        break;
    }
}

void TurnDevice::advance(A event, P &remote) {
    struct Edge {
        A action;
        P before, after;
    };
    constexpr Edge moves[] = {{A::close_input, P::capture, P::thinking},
                              {A::reply, P::thinking, P::reply},
                              {A::end_media, P::playing, P::draining},
                              {A::drain, P::draining, P::reply},
                              {A::finish, P::reply, P::idle},
                              {A::finish, P::thinking, P::idle}};
    if (view.phase == P::waiting) {
        if (event == A::finish) {
            retired = P::idle;
        }
        if (event != A::close_input && event != A::reply) {
            return;
        }
    }
    const auto *edge = std::find_if(std::begin(moves), std::end(moves), [&](Edge candidate) {
        return candidate.action == event && candidate.before == remote;
    });
    if (edge != std::end(moves)) {
        remote = edge->after;
    }
}

ResumeState ResumeDevice::step(Link event, Port &port) {
    using C = Connection;
    using L = Link;
    auto &s = view;
    if (event == L::boundary) {
        clock += 60000;
    }
    if (event == L::expire) {
        clock += 60001;
    }
    if (event == L::loss) {
        if (s.phase == C::active) {
            port({Effect::fence, s.settled + 1});
        }
        if (s.phase == C::active || s.phase == C::ready || s.phase == C::cancelling) {
            ended = clock;
        }
        s.phase = C::closed;
    }
    switch (s.phase) {
    case C::closed:
        if (event == L::connect) {
            port({Effect::hello, s.sid, s.settled});
            s.phase = C::negotiating;
        }
        break;
    case C::negotiating:
        if (event == L::lose_ack) {
            ++socket;
            s.phase = C::closed;
        }
        if (event == L::accept || event == L::fresh || event == L::foreign) {
            s.context = Context::fresh;
            if (event != L::fresh && s.sid) {
                s.context = event == L::accept && clock - ended <= 60000 ? Context::resumed
                                                                         : Context::expired;
                if (fault == Fault::replay && s.context == Context::resumed) {
                    port({Effect::play, 1, 2});
                }
            }
            s.sid = ++socket;
            s.phase = C::ready;
            s.settled = 0;
        }
        break;
    case C::ready:
        if (event == L::open) {
            s.phase = C::active;
            port({Effect::open, s.settled + 1, s.settled * 2 + 1});
        }
        break;
    case C::active:
        if (event == L::finish) {
            s.phase = C::ready;
            ++s.settled;
        }
        if (event == L::cancel) {
            s.phase = C::cancelling;
            port({Effect::fence, s.settled + 1});
            port({Effect::cancel, s.settled + 1});
        }
        break;
    case C::cancelling:
        if (event == L::ack) {
            s.phase = C::ready;
            ++s.settled;
        }
        break;
    }
    return s;
}

ResumeState ComposedDevice::snapshot() const {
    using C = Connection;
    auto phase = connecting ? C::negotiating : C::closed;
    const auto turn = owner.view.phase;
    if (online) {
        phase = turn == P::waiting ? C::cancelling : turn == P::idle ? C::ready : C::active;
    }
    const auto settled = owner.view.turn - (turn == P::idle ? 0U : 1U);
    return {phase, context, sid, settled};
}

void ComposedDevice::route(Link event, Port &port) {
    switch (event) {
    case Link::open:
        owner.step({A::start}, port);
        owner.step({A::commit}, port);
        break;
    case Link::cancel:
        owner.step({A::abort}, port);
        break;
    case Link::finish:
        owner.step({A::close_input}, port);
        owner.step({A::finish}, port);
        break;
    case Link::ack:
        if (owner.view.phase == P::waiting) {
            owner.step({A::ack}, port);
        }
        break;
    case Link::loss:
        if (owner.view.phase == P::capture) {
            port({Effect::fence, owner.view.turn});
        }
        elapsed = 0;
        online = false;
        break;
    case Link::callback:
        owner.step({A::callback, sid - 1, 1, 1, owner.view.token}, port);
        break;
    case Link::pump:
        owner.step({A::pump}, port);
        break;
    default:
        break;
    }
}

ResumeState ComposedDevice::step(Link event, Port &port) {
    if (online) {
        route(event, port);
    } else if (event == Link::boundary || event == Link::expire) {
        elapsed += event == Link::boundary ? 60000 : 60001;
    } else if (!connecting && event == Link::connect) {
        port({Effect::hello, sid, snapshot().settled});
        connecting = true;
    } else if (connecting) {
        if (event == Link::loss || event == Link::lose_ack) {
            connecting = false;
            if (event == Link::lose_ack) {
                ++issued;
            }
        } else if (event == Link::accept || event == Link::foreign || event == Link::fresh) {
            context = Context::expired;
            if (sid == 0 || event == Link::fresh) {
                context = Context::fresh;
            } else if (elapsed < 60001 && event == Link::accept) {
                context = Context::resumed;
            }
            const auto token = owner.view.token;
            owner = {};
            sid = ++issued;
            owner.view.sid = sid;
            owner.view.token = token;
            connecting = false;
            online = true;
        }
    }
    return snapshot();
}

using U = Update;
using S = Stage;

void ReleaseDevice::decide(Outcome result, Port &port) {
    auto &v = view;
    v.outcome = result;
    v.last = v.high;
    port({Effect::persist, static_cast<unsigned>(v.last), static_cast<unsigned>(result)});
    v.phase = S::idle;
    v.valid = false;
    if (result == Outcome::confirmed) {
        v.confirmed = v.running;
    }
    v.running = v.confirmed;
    v.selected = v.confirmed;
}

void ReleaseDevice::trial(U a, Port &port) {
    auto &v = view;
    if (a == U::previous) {
        decide(Outcome::rolled_back, port);
        return;
    }
    if (v.phase == S::selected) {
        if (a == U::reset) {
            v.running = v.selected;
            v.phase = S::pending_boot;
        }
        return;
    }
    switch (a) {
    case U::healthy:
    case U::mark_valid:
        if (!v.valid) {
            v.valid = true;
            port({Effect::valid, v.running});
        }
        if (a == U::healthy) {
            decide(Outcome::confirmed, port);
        }
        break;
    case U::reset:
    case U::timeout:
    case U::failure:
        if (a == U::reset && fault == Fault::keep_trial) {
            v.valid = true;
        }
        decide(v.valid ? Outcome::confirmed : Outcome::rolled_back, port);
        break;
    default:
        break;
    }
}

ReleaseState ReleaseDevice::step(Request e, Port &port) {
    auto &v = view;
    if (v.phase == S::pending_boot || v.phase == S::selected) {
        const bool health = e.action == U::healthy || e.action == U::mark_valid;
        trial(health && e.elapsed_ms >= 30001 ? U::timeout : e.action, port);
        return v;
    }
    switch (e.action) {
    case U::offer:
    case U::installed:
    case U::incompatible:
        if (v.phase != S::idle || e.selection <= v.last || e.selection < v.high) {
            break;
        }
        if (e.selection > v.high) {
            v.attempts = 0;
            v.high = e.selection;
        }
        if (e.action == U::incompatible) {
            break;
        }
        v.phase = S::offered;
        if (e.action == U::installed) {
            decide(Outcome::confirmed, port);
        }
        break;
    case U::withdraw:
        v.phase = S::idle;
        if (fault == Fault::refund) {
            v.attempts = 0;
        }
        break;
    case U::download:
        if (v.phase == S::offered) {
            v.phase = S::downloading;
            port({Effect::stage, 1 - v.running});
        }
        break;
    case U::bad:
    case U::reset:
        if (v.phase == S::downloading) {
            v.phase = S::offered;
            if (++v.attempts >= 3) {
                decide(Outcome::failed, port);
            }
        }
        break;
    case U::verified:
        if (v.phase == S::downloading) {
            v.phase = S::verified;
        }
        break;
    case U::select:
        if (v.phase == S::verified) {
            v.phase = S::selected;
            v.selected = 1 - v.running;
            port({Effect::select, v.selected});
            if (fault == Fault::retry_selection) {
                port({Effect::select, v.selected});
            }
        }
        break;
    default:
        break;
    }
    return v;
}
} // namespace harness
