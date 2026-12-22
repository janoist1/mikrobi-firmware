#include "subjects.hpp"

namespace harness {
using A = Action;
using P = Phase;
using K = Kind;

void TurnDevice::open(A action, Port &port) {
    auto &s = view;
    if (action == A::start) {
        if (s.phase == P::idle) {
            s.phase = P::queued;
            ++s.token;
        }
        return;
    }
    const bool reserved = s.phase == P::reserved;
    if (action == A::commit ? !(reserved || s.phase == P::queued) : s.phase != P::idle) {
        return;
    }
    if (!reserved) {
        ++s.turn;
        base = s.playback;
        up = latest = 0;
        kind = K::answer;
        acknowledged = answered = false;
    }
    if (action == A::commit) {
        if (reserved) {
            ++s.token;
        }
        s.phase = P::capture;
        s.upload += s.upload ? 2 : 1;
        up = s.upload;
        port({Effect::open, s.turn, up});
    } else {
        const bool reserve = action == A::reserve;
        s.phase = reserve ? P::reserved : P::thinking;
        if (!reserve) {
            kind = action == A::notify ? K::notice : K::greeting;
        }
        port({reserve               ? Effect::reserve
              : action == A::notify ? Effect::notify
                                    : Effect::greeting,
              s.turn});
    }
}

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
    if (!local && !acknowledged) {
        port({Effect::cancelled, s.turn, latest});
        if (fault == Fault::duplicate_ack) {
            port({Effect::cancelled, s.turn, latest});
        }
        acknowledged = true;
    }
}

void TurnDevice::dispatch(const Input &e, Port &port) {
    if (e.sid != view.sid || e.turn != view.turn) {
        return;
    }
    const auto p = view.phase;
    const bool late =
        fault == Fault::upload_closed && (p == P::thinking || p == P::reply || p == P::playing);
    if ((p == P::capture || late) && up && e.stream == up &&
        (e.token == view.token ||
         (fault == Fault::old_token && e.token && e.token + 1 == view.token))) {
        port({Effect::upload, e.turn, e.stream});
    }
    if ((p == P::playing || p == P::draining) &&
        (e.stream == latest ||
         (fault == Fault::stale_stream && e.stream && e.stream < latest && !(e.stream % 2)))) {
        port({Effect::play, e.turn, e.stream});
    }
}

void TurnDevice::fail(Port &port) {
    if (view.phase != P::waiting && view.phase != P::queued && view.phase != P::idle) {
        port({Effect::fence, view.turn});
    }
    port({Effect::close, 1002});
    view.phase = P::closed;
}

void TurnDevice::control(const Input &e, Port &port) {
    auto &s = view;
    const auto a = e.action;
    const bool opener = a == A::answer || a == A::filler;
    if (fault != Fault::ignore_ids) {
        if (e.sid && e.sid < s.sid) {
            return;
        }
        if (!e.turn || e.turn > s.turn || e.sid != s.sid) {
            fail(port);
            return;
        }
        if (e.turn != s.turn) {
            if (opener) {
                fail(port);
            }
            return;
        }
    }
    if (a == A::peer_cancel) {
        if (e.stream &&
            (e.stream % 2 ? e.stream != up : e.stream <= base || e.stream > s.playback)) {
            fail(port);
        } else {
            stop(false, port);
        }
        return;
    }
    const bool waiting = s.phase == P::waiting;
    auto &phase = waiting ? retired : s.phase;
    if (!waiting && (phase == P::idle || phase == P::queued)) {
        if (opener) {
            fail(port);
        }
        return;
    }
    if (opener) {
        if (phase != P::reply || answered || e.stream != s.playback + 2 ||
            (a == A::answer ? e.kind != kind : !up)) {
            fail(port);
            return;
        }
        s.playback += 2;
        if (waiting) {
            retired = P::idle;
        } else {
            latest = s.playback;
            answered = a == A::answer;
            s.phase = P::playing;
        }
    } else if (a == A::ack && waiting) {
        s.phase = P::idle;
    } else if (a == A::peer_close && up && e.stream == up) {
        if (phase == P::capture) {
            phase = P::thinking;
        }
    } else if (a == A::reply && phase == P::thinking &&
               (e.kind == kind || (up && e.kind == K::story))) {
        kind = e.kind;
        phase = P::reply;
    } else if (a == A::finish && (waiting || phase == P::reply || phase == P::thinking)) {
        phase = P::idle;
        answered = false;
    } else if (!waiting) {
        if (a != A::end_media || !e.stream || e.stream % 2 || e.stream > s.playback) {
            fail(port);
        } else if (phase == P::playing && e.stream == latest) {
            phase = P::draining;
        }
    }
}

TurnState TurnDevice::step(const Input &e, Port &port) {
    auto &s = view;
    const auto a = e.action;
    if (s.phase == P::closed) {
        if (a == A::reconnect) {
            const auto sid = s.sid + 1, token = s.token;
            *this = TurnDevice{fault};
            view.sid = sid;
            view.token = token;
        }
    } else if (a <= A::notify) {
        open(a, port);
    } else if (a >= A::peer_close) {
        control(e, port);
    } else if (a == A::close_input && s.phase == P::capture) {
        s.phase = P::thinking;
        port({Effect::listen_close, s.turn, up});
    } else if (a == A::drain && s.phase == P::draining) {
        s.phase = P::reply;
        port({Effect::playout, s.turn, latest});
    } else if (a == A::abort) {
        stop(true, port);
    } else if (a == A::callback) {
        dispatch(e, port);
    } else if (a == A::pump && delay && --delay == 0) {
        port({Effect::upload, s.turn});
    } else if (a == A::blocked_abort && s.phase == P::queued) {
        s.phase = P::idle;
    } else if (a == A::blocked_abort && s.phase >= P::reserved && s.phase <= P::draining) {
        port({Effect::fence, s.turn});
        port({Effect::close});
        s.phase = P::closed;
    } else if (a == A::timeout && s.phase == P::waiting) {
        s.phase = P::closed;
        port({Effect::close});
    }
    return s;
}

TurnState LedgerTurn::snapshot() const {
    const auto phase = closed ? P::closed : queued ? P::queued : waiting ? P::waiting : tx.phase;
    return {phase, turn, down, cookie, session, uploads ? 2 * uploads - 1 : 0};
}

// False means a protocol error. While waiting, only a new opener can
// violate ordering. Playback already on the wire cannot create a drain.
bool LedgerTurn::transition(const Input &e) {
    auto &p = tx.phase;
    switch (e.action) {
    case A::answer:
    case A::filler:
        if (p != P::reply || e.stream != down + 2 || tx.final) {
            return false;
        }
        if (e.action == A::filler ? !tx.up : e.kind != tx.role) {
            return false;
        }
        down = e.stream;
        p = waiting ? P::idle : P::playing;
        if (!waiting) {
            tx.last = down;
            tx.final = e.action == A::answer;
        }
        return true;
    case A::reply:
        if (p != P::thinking || (e.kind != tx.role && !(tx.up && e.kind == K::story))) {
            return waiting;
        }
        p = P::reply;
        tx.role = e.kind;
        return true;
    case A::peer_close:
        if (!tx.up || tx.up != e.stream) {
            return waiting;
        }
        if (p == P::capture) {
            p = P::thinking;
        }
        return true;
    case A::finish:
        if (!waiting && p != P::reply && p != P::thinking) {
            return false;
        }
        p = P::idle;
        return true;
    case A::end_media:
        if (waiting) {
            return true;
        }
        if (!e.stream || e.stream > down || e.stream % 2) {
            return false;
        }
        if (p == P::playing && e.stream == down) {
            p = P::draining;
        }
        return true;
    default:
        return false;
    }
}

bool LedgerTurn::peer(const Input &e, Port &port) {
    if (e.sid > 0 && e.sid < session) {
        return true;
    }
    if (e.sid != session || e.turn > turn || !e.turn) {
        return false;
    }
    const bool reusable = e.action != A::answer && e.action != A::filler;
    if (e.turn < turn) {
        return reusable;
    }
    if (e.action == A::peer_cancel) {
        const bool media = e.stream >= tx.first && e.stream <= down && !(e.stream % 2);
        if (e.stream && !media && e.stream != tx.up) {
            return false;
        }
        if (!waiting && tx.phase != P::idle) {
            port({Effect::fence, turn});
            tx.phase = P::idle;
        }
        if (!replied) {
            port({Effect::cancelled, turn, tx.last});
            replied = true;
        }
        return true;
    }
    if (!waiting && tx.phase == P::idle) {
        return reusable;
    }
    if (e.action == A::ack && waiting) {
        waiting = false;
        tx.phase = P::idle;
        return true;
    }
    return transition(e);
}

void LedgerTurn::local(const Input &e, Port &port) {
    const auto p = snapshot().phase;
    if (p == P::idle && e.action == A::start) {
        queued = true;
        ++cookie;
        return;
    }
    if (p == P::queued && (e.action == A::abort || e.action == A::blocked_abort)) {
        queued = false;
        return;
    }
    if (e.action == A::commit && (queued || p == P::reserved)) {
        if (queued) {
            ++turn;
            tx = {};
            tx.first = down + 2;
            replied = false;
        } else {
            ++cookie;
        }
        queued = false;
        tx.phase = P::capture;
        tx.up = 2 * ++uploads - 1;
        port({Effect::open, turn, tx.up});
    }
    if (p == P::idle &&
        (e.action == A::reserve || e.action == A::greeting || e.action == A::notify)) {
        ++turn;
        replied = false;
        tx = {};
        tx.first = down + 2;
        tx.phase = P::thinking;
        if (e.action == A::reserve) {
            tx.phase = P::reserved;
            port({Effect::reserve, turn});
        }
        if (e.action == A::greeting) {
            tx.role = K::greeting;
            port({Effect::greeting, turn});
        }
        if (e.action == A::notify) {
            tx.role = K::notice;
            port({Effect::notify, turn});
        }
    }
    if (e.action == A::close_input && p == P::capture) {
        port({Effect::listen_close, turn, tx.up});
        tx.phase = P::thinking;
    }
    if (e.action == A::drain && p == P::draining) {
        port({Effect::playout, turn, tx.last});
        tx.phase = P::reply;
    }
    if (e.action == A::callback && session == e.sid && turn == e.turn) {
        if (p == P::capture && tx.up == e.stream && cookie == e.token) {
            port({Effect::upload, turn, tx.up});
        }
        if ((p == P::playing || p == P::draining) && tx.last == e.stream) {
            port({Effect::play, turn, tx.last});
        }
    }
}

TurnState LedgerTurn::step(const Input &e, Port &port) {
    const bool live = tx.phase != P::idle && !waiting;
    if (closed) {
        if (e.action == A::reconnect) {
            ++session;
            closed = queued = waiting = replied = false;
            turn = uploads = down = 0;
            tx = {};
        }
    } else if (e.action >= A::peer_close) {
        if (!peer(e, port)) {
            if (live) {
                port({Effect::fence, turn});
            }
            port({Effect::close, 1002});
            closed = true;
        }
    } else if (live && (e.action == A::abort || e.action == A::blocked_abort)) {
        port({Effect::fence, turn});
        if (e.action == A::abort) {
            port({Effect::cancel, turn});
            waiting = true;
        } else {
            port({Effect::close});
            closed = true;
        }
    } else if (waiting && e.action == A::timeout) {
        port({Effect::close});
        closed = true;
    } else {
        local(e, port);
    }
    return snapshot();
}
} // namespace harness
