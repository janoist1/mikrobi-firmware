#include "subjects.hpp"
namespace harness {
using A = Action;
using P = Phase;
ResumeState ResumeDevice::step(HelloAck ack, Port &port) {
    const bool fresh = !ack.offered || !ack.selected;
    if (ack.sid != ack.offered && (ack.context == Context::fresh) == fresh) {
        socket = ack.sid;
        view = {Connection::ready, ack.context, socket, 0};
    } else {
        view.phase = Connection::closed;
        port({Effect::close, 1002});
    }
    return view;
}

ResumeState ResumeDevice::step(Link event, Port &port) {
    using C = Connection;
    using L = Link;
    auto &s = view;
    clock += advance_ms(event);
    if (s.phase == C::cancelling && clock >= deadline) {
        ended = deadline;
        s.phase = C::closed;
        port({Effect::close});
    }
    if ((event == L::ack && s.phase == C::active) ||
        (s.phase == C::ready && !s.settled && (event == L::ack || event == L::finish))) {
        if (s.phase == C::active) {
            if (fault == Fault::ignore_ack) {
                return s;
            }
            port({Effect::fence, s.settled + 1});
        }
        port({Effect::close, 1002});
        ended = clock;
        s.phase = C::closed;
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
            deadline = clock + (fault == Fault::late_deadline ? 1001U : 1000U);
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
    const auto settled = owner.view.turn - (turn == P::idle || !owner.view.turn ? 0U : 1U);
    return {phase, context, sid, settled};
}

void ComposedDevice::route(Link event, Port &port) {
    switch (event) {
    case Link::open:
        owner.step({A::start}, port);
        owner.step({A::commit}, port);
        break;
    case Link::cancel:
        if (owner.view.phase == P::capture) {
            remaining = 1000;
        }
        owner.step({A::abort}, port);
        break;
    case Link::finish:
        if (owner.view.phase == P::capture) {
            owner.step({A::peer_close, sid, owner.view.turn, owner.view.upload}, port);
        }
        [[fallthrough]];
    case Link::ack:
        owner.step({event == Link::finish ? A::finish : A::ack, sid, owner.view.turn}, port);
        if (owner.view.phase == P::closed) {
            online = false;
            elapsed = 0;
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

ResumeState ComposedDevice::step(HelloAck ack, Port &port) {
    connecting = false;
    const bool allowed =
        ack.context == Context::fresh ? !ack.selected || !ack.offered : ack.selected && ack.offered;
    if (!allowed || ack.offered == ack.sid) {
        port({Effect::close, 1002});
    } else {
        context = ack.context;
        issued = sid = owner.view.sid = ack.sid;
        online = true;
    }
    return snapshot();
}

ResumeState ComposedDevice::step(Link event, Port &port) {
    const auto delta = advance_ms(event);
    if (online && owner.view.phase == P::waiting && delta) {
        if (delta >= remaining) {
            owner.step({A::timeout}, port);
            online = false;
            elapsed = delta - remaining;
        } else {
            remaining -= delta;
        }
    } else if (online) {
        route(event, port);
    } else if (delta) {
        elapsed += delta;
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
    if (a == U::boot_previous) {
        decide(Outcome::rolled_back, port);
        return;
    }
    if (v.phase == S::selected) {
        if (a == U::reset && v.selected == v.running) {
            decide(Outcome::rolled_back, port);
        } else if ((a == U::boot_candidate || a == U::reset) && v.selected != v.running) {
            v.running = v.selected;
            v.phase = S::pending_boot;
        }
        return;
    }
    if (a == U::boot_candidate && v.valid) {
        decide(Outcome::confirmed, port);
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
    case U::fail:
        if (a == U::reset && fault == Fault::keep_trial) {
            v.valid = true;
        }
        decide(v.valid ? Outcome::confirmed : Outcome::rolled_back, port);
        break;
    default:
        break;
    }
}

ReleaseState ReleaseDevice::step(const Request &e, Port &port) {
    auto &v = view;
    if (v.phase == S::pending_boot || v.phase == S::selected) {
        const bool health = e.action == U::healthy || e.action == U::mark_valid;
        trial(health && e.elapsed_ms >= 30001 ? U::timeout : e.action, port);
        return v;
    }
    switch (e.action) {
    case U::offer:
        if (v.phase != S::idle || e.selection <= v.last || e.selection < v.high) {
            break;
        }
        if (e.selection > v.high) {
            v.attempts = 0;
            v.high = e.selection;
        }
        if (e.check == CheckResult::incompatible) {
            break;
        }
        v.phase = S::offered;
        if (e.check == CheckResult::installed) {
            decide(Outcome::confirmed, port);
        }
        break;
    case U::replace:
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
    case U::finish:
        if (e.check == CheckResult::good) {
            if (v.phase == S::downloading) {
                v.phase = S::verified;
            }
            break;
        }
        [[fallthrough]];
    case U::stall:
    case U::artifact_error:
    case U::timeout:
    case U::reset:
        if (v.phase == S::downloading) {
            if (e.action == U::timeout && fault == Fault::free_timeout) {
                break;
            }
            v.phase = S::offered;
            if (++v.attempts >= 3) {
                decide(Outcome::failed, port);
            }
        }
        break;
    case U::select:
        if (v.phase == S::verified) {
            v.phase = S::selected;
            const Attempt persist{Effect::persist, static_cast<unsigned>(v.high), selected_mark};
            if (fault != Fault::select_first) {
                port(persist);
            }
            if (e.cut_after_persist && fault != Fault::select_first) {
                break;
            }
            v.selected = 1 - v.running;
            port({Effect::select, v.selected});
            if (fault == Fault::select_first) {
                port(persist);
            }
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
void Slots::complete(Outcome outcome, Port &port) {
    concluded = seen;
    result = outcome;
    port({Effect::persist, static_cast<unsigned>(seen), static_cast<unsigned>(result)});
    if (outcome == Outcome::confirmed) {
        old = selector;
    }
    selector = old;
    marked = false;
    journal = S::idle;
}

ReleaseState Slots::step(const Request &e, Port &port) {
    const auto a = e.action;
    if (journal < S::selected && (a == U::withdraw || a == U::replace)) {
        journal = S::idle;
    }
    switch (journal) {
    case S::idle:
        if (a != U::offer || e.selection < seen || e.selection <= concluded) {
            break;
        }
        if (seen != e.selection) {
            seen = e.selection;
            tries = 0;
        }
        if (e.check == CheckResult::installed) {
            complete(Outcome::confirmed, port);
        } else if (e.check != CheckResult::incompatible) {
            journal = S::offered;
        }
        break;
    case S::offered:
        if (a == U::download) {
            journal = S::downloading;
            port({Effect::stage, old ^ 1U});
        }
        break;
    case S::downloading:
        if (a == U::finish && e.check == CheckResult::good) {
            journal = S::verified;
        } else if (a == U::reset || a == U::timeout || a == U::stall || a == U::artifact_error ||
                   a == U::finish) {
            journal = S::offered;
            if (++tries == 3) {
                complete(Outcome::failed, port);
            }
        }
        break;
    case S::verified:
        if (a == U::select) {
            journal = S::selected;
            port({Effect::persist, static_cast<unsigned>(seen), selected_mark});
            if (!e.cut_after_persist) {
                selector ^= 1;
                port({Effect::select, selector});
            }
        }
        break;
    case S::selected:
        if (a == U::boot_previous || (a == U::reset && selector == old)) {
            complete(Outcome::rolled_back, port);
        } else if (selector != old && (a == U::reset || a == U::boot_candidate)) {
            journal = S::pending_boot;
        }
        break;
    case S::pending_boot:
        if (a == U::boot_previous) {
            complete(Outcome::rolled_back, port);
            break;
        }
        if (a == U::mark_valid || a == U::healthy) {
            if (!marked && e.elapsed_ms <= 30000) {
                marked = true;
                port({Effect::valid, selector});
            }
            if (marked && a == U::mark_valid) {
                break;
            }
        } else if (a != U::reset && a != U::fail && a != U::timeout &&
                   !(a == U::boot_candidate && marked)) {
            break;
        }
        complete(marked ? Outcome::confirmed : Outcome::rolled_back, port);
        break;
    }
    return {
        journal,  result, seen, concluded, tries, old, journal == S::pending_boot ? selector : old,
        selector, marked};
}
} // namespace harness
