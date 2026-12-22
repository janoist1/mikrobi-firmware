#include "turn.hpp"

#include <tuple>

namespace harness {
using A = Action;
using P = Phase;
using K = Kind;

std::ostream &operator<<(std::ostream &out, const Input &e) {
    constexpr const char *names[] = {
        "start", "commit",        "reserve", "greeting",  "notify",   "close_input", "drain",
        "abort", "blocked_abort", "timeout", "callback",  "pump",     "reconnect",   "peer_close",
        "reply", "filler",        "answer",  "end_media", "finish",   "peer_cancel", "ack",
        "count", "block",         "unblock", "packet",    "progress", "call"};
    return out << names[static_cast<unsigned>(e.action)] << "(sid=" << e.sid << " turn=" << e.turn
               << " stream=" << e.stream << " token=" << e.token
               << " kind=" << static_cast<unsigned>(e.kind) << " played=" << e.played << ")";
}
std::ostream &operator<<(std::ostream &out, const TurnState &s) {
    constexpr const char *names[] = {"idle",  "queued",  "reserved", "capture", "thinking",
                                     "reply", "playing", "draining", "waiting", "closed"};
    return out << names[static_cast<unsigned>(s.phase)] << "(sid=" << s.sid << " turn=" << s.turn
               << " up=" << s.upload << " down=" << s.playback << " token=" << s.token << ")";
}
bool TurnState::operator==(const TurnState &s) const {
    return std::tie(phase, sid, turn, upload, playback, token) ==
           std::tie(s.phase, s.sid, s.turn, s.upload, s.playback, s.token);
}
bool TurnState::invariant() const {
    return sid && playback % 2 == 0 && (!upload || upload % 2 == 1) &&
           (phase < P::reserved || phase == P::closed || turn) &&
           (phase != P::capture || (token && upload)) &&
           ((phase != P::playing && phase != P::draining) || playback);
}

Input Turn::generate(Draws &random) const {
    const auto &s = state;
    const A forward[] = {A::start,       A::commit, A::commit,
                         A::close_input, A::reply,  answered ? A::finish : A::answer,
                         A::end_media,   A::drain,  A::ack,
                         A::reconnect};
    auto action = forward[static_cast<unsigned>(s.phase)];
    if (random.below(2) == 0) {
        action = static_cast<A>(random.below(static_cast<unsigned>(A::count)));
    }
    // Probe the last upload even after close, drain, fence and session teardown.
    if (current_up && random.below(6) == 0) {
        return {A::callback, s.sid, s.turn, current_up, s.token};
    }
    if ((s.phase == P::capture || s.phase == P::playing) && random.below(3) == 0) {
        action = A::callback;
    }
    const bool opener = action == A::answer || action == A::filler;
    unsigned stream = 0;
    if (opener) {
        stream = s.playback + 2;
    }
    if (action == A::end_media) {
        stream = s.playback;
    }
    if (action == A::peer_close) {
        stream = current_up;
    }
    if (action == A::callback || action == A::abort) {
        stream = s.phase == P::capture ? current_up : latest;
    }
    Input event{action, s.sid, s.turn, stream, s.token, kind};
    switch (random.below(12)) {
    case 0:
        --event.sid;
        break;
    case 1:
        if (event.turn) {
            --event.turn;
        }
        break;
    case 2:
        if (event.token) {
            --event.token;
        }
        break;
    case 3:
        if (stream) {
            event.stream = stream > 2 ? stream - 2 : stream + 2;
        }
        break;
    case 4:
        ++event.turn;
        break;
    case 5:
        if (action == A::peer_cancel) {
            event.stream = s.upload;
        }
        break;
    case 6:
        event.kind = K::story;
        break;
    default:
        break;
    }
    return event;
}

void Turn::send(Attempt attempt, Port &port) {
    if (blocked) {
        pending.push_back(attempt);
        result = Result::queued;
    } else {
        port(attempt);
    }
}

void Turn::fence(Port &port) {
    pending.clear();
    port({Effect::fence, state.turn});
}

void Turn::fatal(Port &port) {
    if (state.phase >= P::reserved && state.phase <= P::draining) {
        fence(port);
    }
    state.phase = P::closed;
    port({Effect::close, 1002});
    result = Result::close;
}

void Turn::begin(A a, Port &port) {
    auto &s = state;
    if (a == A::start && s.phase == P::idle) {
        s.phase = P::queued;
        ++s.token;
        return;
    }
    if (a == A::commit && s.phase == P::reserved) {
        ++s.token;
    } else {
        if (a == A::commit ? s.phase != P::queued : s.phase != P::idle) {
            return;
        }
        ++s.turn;
        latest = current_up = played = 0;
        before_down = s.playback;
        acknowledged = answered = false;
        kind = K::answer;
    }
    if (a == A::commit) {
        s.phase = P::capture;
        s.upload = s.upload ? s.upload + 2 : 1;
        current_up = s.upload;
        port({Effect::open, s.turn, s.upload});
    } else if (a == A::reserve) {
        s.phase = P::reserved;
        port({Effect::reserve, s.turn});
    } else {
        kind = a == A::greeting ? K::greeting : K::notice;
        s.phase = P::thinking;
        port({a == A::greeting ? Effect::greeting : Effect::notify, s.turn});
    }
}

void Turn::local(const Input &e, Port &port) {
    auto &s = state;
    const auto a = e.action;
    if (a <= A::notify) {
        begin(a, port);
    }
    if (a == A::close_input && s.phase == P::capture) {
        port({Effect::listen_close, s.turn, s.upload});
        s.phase = P::thinking;
    }
    if ((a == A::drain && s.phase == P::draining) || (a == A::progress && s.phase == P::playing)) {
        played = e.played;
        send({a == A::drain ? Effect::playout : Effect::progress, s.turn, latest, played}, port);
        if (!blocked && a == A::drain) {
            s.phase = P::reply;
        }
    }
    if (a == A::callback && e.sid == s.sid && e.turn == s.turn) {
        if (s.phase == P::capture && e.stream == current_up && e.token == s.token) {
            send({Effect::upload, s.turn, current_up}, port);
        }
        if ((s.phase == P::playing || s.phase == P::draining) && e.stream == latest) {
            port({Effect::play, s.turn, latest});
        }
    }
    if (a == A::abort || a == A::blocked_abort) {
        if (s.phase == P::queued) {
            s.phase = P::idle;
        }
        if (s.phase >= P::reserved && s.phase <= P::draining) {
            crossed = s.phase;
            fence(port);
            s.phase = a == A::abort ? P::waiting : P::closed;
            if (a == A::abort) {
                send({Effect::cancel, s.turn}, port);
            } else {
                port({Effect::close});
            }
        }
    }
    if (a == A::timeout && s.phase == P::waiting) {
        s.phase = P::closed;
        port({Effect::close});
    }
}

void Turn::retired(const Input &e, Port &port) {
    result = Result::discard;
    const bool waiting = state.phase == P::waiting && e.turn == state.turn;
    if (e.action == A::answer || e.action == A::filler) {
        if (!waiting || crossed != P::reply || answered || e.stream != state.playback + 2 ||
            (e.action == A::filler ? !current_up : e.kind != kind)) {
            fatal(port);
            return;
        }
        state.playback = e.stream;
        crossed = P::idle;
    }
    if (!waiting) {
        return;
    }
    if (e.action == A::peer_close && crossed == P::capture && e.stream == current_up) {
        crossed = P::thinking;
    }
    if (e.action == A::reply && crossed == P::thinking &&
        (e.kind == kind || (current_up && e.kind == K::story))) {
        kind = e.kind;
        crossed = P::reply;
    }
    if (e.action == A::finish) {
        crossed = P::idle;
    }
    if (e.action == A::ack) {
        state.phase = P::idle;
        result = Result::accept;
    }
}

void Turn::active(const Input &e, Port &port) {
    auto &s = state;
    const auto a = e.action;
    if (a == A::peer_close && current_up && e.stream == current_up) {
        if (s.phase == P::capture) {
            s.phase = P::thinking;
        } else {
            result = Result::discard;
        }
    } else if (a == A::reply && s.phase == P::thinking &&
               (e.kind == kind || (current_up && e.kind == K::story))) {
        kind = e.kind;
        s.phase = P::reply;
    } else if ((a == A::answer || a == A::filler) && s.phase == P::reply && !answered &&
               e.stream == s.playback + 2 && (a == A::filler ? current_up != 0 : e.kind == kind)) {
        answered = a == A::answer;
        played = 0;
        latest = s.playback = e.stream;
        s.phase = P::playing;
    } else if (a == A::end_media && e.stream && e.stream % 2 == 0 && e.stream <= s.playback) {
        if (s.phase == P::playing && e.stream == latest) {
            s.phase = P::draining;
        } else {
            result = Result::discard;
        }
    } else if (a == A::finish && (s.phase == P::thinking || s.phase == P::reply)) {
        s.phase = P::idle;
    } else if (a == A::call) {
        port({Effect::tool, s.turn});
    } else {
        fatal(port);
    }
}

void Turn::control(const Input &e, Port &port) {
    auto &s = state;
    if (e.sid && e.sid < s.sid) {
        result = Result::discard;
        return;
    }
    if (e.sid != s.sid || !e.turn || e.turn > s.turn) {
        fatal(port);
        return;
    }
    const bool live = e.turn == s.turn && s.phase >= P::reserved && s.phase <= P::draining;
    if (e.action == A::peer_cancel && e.turn == s.turn) {
        if (e.stream && e.stream != current_up &&
            !(e.stream % 2 == 0 && e.stream > before_down && e.stream <= s.playback)) {
            fatal(port);
            return;
        }
        if (acknowledged) {
            result = Result::discard;
            return;
        }
        if (live) {
            fence(port);
            s.phase = P::idle;
        }
        acknowledged = true;
        send({Effect::cancelled, s.turn, latest, played}, port);
        result = Result::accept;
    } else if (!live) {
        retired(e, port);
    } else {
        active(e, port);
    }
}

TurnState Turn::step(const Input &e, Port &port) {
    result = Result::accept;
    if (state.phase == P::closed) {
        if (e.action == A::reconnect) {
            const auto sid = state.sid + 1, token = state.token;
            *this = Turn{};
            state.sid = sid;
            state.token = token;
        }
    } else if (e.action == A::block) {
        blocked = true;
    } else if (e.action == A::unblock) {
        blocked = false;
        for (const auto &item : pending) {
            port(item);
            if (item.effect == Effect::playout && state.phase == P::draining) {
                state.phase = P::reply;
            }
        }
        pending.clear();
    } else if (e.action == A::packet) {
        if (!e.stream || e.stream % 2 || e.stream > state.playback) {
            fatal(port);
        } else if (state.phase == P::playing && e.stream == latest) {
            port({Effect::receive, state.turn, latest});
        } else {
            result = Result::discard;
        }
    } else if (e.action < A::peer_close || e.action == A::progress) {
        local(e, port);
    } else {
        control(e, port);
    }
    return state;
}
} // namespace harness
