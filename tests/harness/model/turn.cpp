#include "turn.hpp"

#include <tuple>

namespace harness {
using A = Action;
using P = Phase;

bool TurnState::operator==(const TurnState &other) const {
    return std::tie(phase, turn, playback, token, sid, answered, acknowledged) ==
           std::tie(other.phase, other.turn, other.playback, other.token, other.sid, other.answered,
                    other.acknowledged);
}

bool TurnState::invariant() const {
    return sid != 0 && playback % 2 == 0 && token >= turn &&
           (phase == P::idle || phase == P::queued || phase == P::closed || turn > 0) &&
           ((phase != P::playing && phase != P::draining) || playback > 0);
}

Input Turn::generate(Draws &random) const {
    // Bias towards progress without filtering disabled inputs or stale callbacks.
    const A forward[] = {A::start,
                         A::commit,
                         A::close_input,
                         A::reply,
                         state.answered ? A::finish : A::answer,
                         A::end_media,
                         A::drain,
                         A::ack,
                         A::reconnect};
    auto action = forward[static_cast<unsigned>(state.phase)];
    if (random.below(2) == 0) {
        action = static_cast<A>(random.below(static_cast<unsigned>(A::count)));
    }
    if ((state.phase == P::playing || state.phase == P::capture) && random.below(3) == 0) {
        action = A::callback;
    }
    const auto stream = state.phase == P::capture ? 2 * state.turn - 1 : state.playback;
    Input event{action, state.sid, state.turn, stream, state.token};
    switch (random.below(8)) {
    case 0:
        --event.sid;
        break;
    case 1:
        event.turn = 0;
        break;
    case 2:
        event.token = 0;
        break;
    case 3:
        event.stream = stream > 2 ? stream - 2 : stream + 2;
        break;
    default:
        break;
    }
    return event;
}

namespace {
void callback(const TurnState &s, const Input &e, Port &port) {
    if (e.sid != s.sid || e.turn != s.turn) {
        return;
    }
    if (s.phase == P::capture && e.stream == s.turn * 2 - 1 && e.token == s.token) {
        port({Effect::upload, s.turn, e.stream});
    }
    if ((s.phase == P::playing || s.phase == P::draining) && e.stream == s.playback) {
        port({Effect::play, s.turn, e.stream});
    }
}
} // namespace

void Turn::cancel(A action, Port &port) {
    auto &s = state;
    if (s.phase == P::queued && action == A::abort) {
        s.phase = P::idle;
        return;
    }
    if (s.phase >= P::capture && s.phase <= P::draining) {
        crossed = s.phase;
        port({Effect::fence, s.turn});
        if (action == A::abort) {
            port({Effect::cancel, s.turn});
            s.phase = P::waiting;
        } else {
            s.phase = P::idle;
        }
    }
    if (action == A::peer_cancel && s.turn && !s.acknowledged) {
        port({Effect::cancelled, s.turn, last_accepted});
        s.acknowledged = true;
    }
}

TurnState Turn::step(const Input &event, Port &port) {
    auto &s = state;
    auto &p = s.phase;
    const auto a = event.action;
    if (p == P::closed) {
        if (a == A::reconnect) {
            s = {P::idle, 0, 0, s.token, s.sid + 1};
            last_accepted = 0;
        }
        return s;
    }
    if ((a == A::blocked_abort || a == A::ack) && p >= P::capture && p <= P::draining) {
        port({Effect::fence, s.turn});
        port({Effect::close});
        p = P::closed;
        return s;
    }
    if (a == A::callback) {
        callback(s, event, port);
    }
    if (a == A::abort || a == A::peer_cancel) {
        cancel(a, port);
    }
    if (p == P::idle && a == A::start) {
        ++s.token;
        p = P::queued;
    }
    if (p == P::queued && a == A::commit) {
        p = P::capture;
        s.acknowledged = s.answered = false;
        last_accepted = 0;
        ++s.turn;
        port({Effect::open, s.turn, 2 * s.turn - 1});
    }
    if (p == P::waiting) {
        crossing(a, port);
    } else {
        advance(a);
    }
    return s;
}

void Turn::crossing(A a, Port &port) {
    auto &s = state;
    auto &p = s.phase;
    if (a == A::ack) {
        p = P::idle;
    }
    if (a == A::timeout) {
        p = P::closed;
        port({Effect::close});
    }
    if (a == A::close_input && crossed == P::capture) {
        crossed = P::thinking;
    }
    if (a == A::reply && crossed == P::thinking) {
        crossed = P::reply;
    }
    if (a == A::finish) {
        crossed = P::idle;
    }
    if ((a == A::answer || a == A::filler) && crossed == P::reply && !s.answered) {
        s.playback += 2;
        crossed = P::idle;
    }
}

void Turn::advance(A a) {
    auto &p = state.phase;
    if (a == A::close_input && p == P::capture) {
        p = P::thinking;
    }
    if (a == A::reply && p == P::thinking) {
        p = P::reply;
    }
    if ((a == A::answer || a == A::filler) && p == P::reply && !state.answered) {
        state.answered = a == A::answer;
        state.playback += 2;
        last_accepted = state.playback;
        p = P::playing;
    }
    if (a == A::end_media && p == P::playing) {
        p = P::draining;
    }
    if (a == A::drain && p == P::draining) {
        p = P::reply;
    }
    if (a == A::finish && (p == P::reply || p == P::thinking)) {
        p = P::idle;
    }
}
} // namespace harness
