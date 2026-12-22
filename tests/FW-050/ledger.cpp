#include "subjects.hpp"

namespace harness {
using A = Action;
using P = Phase;
using K = Kind;

using R = Turn::Result;
void LedgerTurn::emit(Attempt item, Port &port) {
    if (paused) {
        outbox.push_back(item);
        result = R::queued;
        return;
    }
    port(item);
    if (item.effect == Effect::listen_close) {
        tx.phase = P::thinking;
    }
    if (item.effect == Effect::playout) {
        tx.phase = P::reply;
    }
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
        if (tx.ended || p != P::reply || e.stream != down + 2 || tx.final) {
            return false;
        }
        if (e.action == A::filler ? !tx.up : e.kind != tx.role) {
            return false;
        }
        down = e.stream;
        p = waiting ? P::idle : P::playing;
        if (!waiting) {
            tx.played = 0;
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
        if (tx.endpoint) {
            result = R::discard;
            return true;
        }
        if (p != P::capture && p != P::thinking) {
            return waiting;
        }
        if (!waiting) {
            outbox.clear();
        }
        tx.endpoint = true;
        p = P::thinking;
        return true;
    case A::finish:
        if (!waiting) {
            if (p != P::reply && p != P::thinking) {
                return false;
            }
            if (tx.role == K::notice && e.next == Next::listen) {
                return false;
            }
            switch (e.end) {
            case End::empty:
                if (!tx.up || p != P::thinking || e.next == Next::sleep) {
                    return false;
                }
                break;
            case End::busy:
                if (tx.final) {
                    return false;
                }
                break;
            case End::ok:
                if (!tx.final || !tx.played) {
                    return false;
                }
                break;
            case End::expired:
                if (tx.final && !tx.played) {
                    return false;
                }
                break;
            case End::failed:
                break;
            }
        }
        tx.ended = true;
        p = P::idle;
        return true;
    case A::cue:
        if (e.played < tx.played) {
            result = R::discard;
        }
        return waiting || (e.expressions && e.identifier && e.stream == down && p == P::playing);
    case A::end_media:
        if (waiting) {
            return true;
        }
        if (!e.stream || e.stream > down || e.stream % 2) {
            return false;
        }
        if (e.stream == down && p == P::draining) {
            return false;
        }
        if (p == P::playing && e.stream == down) {
            p = P::draining;
        } else {
            result = R::discard;
        }
        return true;
    default:
        return waiting;
    }
}

bool LedgerTurn::peer(const Input &e, Port &port) {
    if (e.action == A::packet) {
        if (!e.stream || e.stream % 2 || e.stream > down) {
            return false;
        }
        if (waiting || tx.phase != P::playing || e.stream != down) {
            result = R::discard;
        } else {
            port({Effect::receive, turn, down});
        }
        return true;
    }
    if (e.sid != session || e.turn > turn || !e.turn || (e.action == A::ack && e.stream)) {
        return false;
    }
    const bool opener = e.action == A::answer || e.action == A::filler;
    if (e.turn < turn) {
        result = R::discard;
        return !opener;
    }
    if (e.action == A::peer_cancel) {
        if (replied) {
            result = R::discard;
            return true;
        }
        const bool media = e.stream >= tx.first && e.stream <= down && !(e.stream % 2);
        if (tx.ended || (e.stream && !media && e.stream != tx.up)) {
            return false;
        }
        if (!waiting) {
            outbox.clear();
            port({Effect::fence, turn});
            tx.phase = P::idle;
        }
        emit({Effect::cancelled, turn, tx.last, tx.played}, port);
        result = R::accept;
        replied = tx.ended = true;
        return true;
    }
    if (!waiting && tx.phase == P::idle) {
        result = R::discard;
        return !opener;
    }
    if (e.action == A::ack && waiting) {
        waiting = false;
        tx.ended = true;
        tx.phase = P::idle;
        return true;
    }
    if (waiting) {
        result = R::discard;
    }
    if (e.action == A::call && !waiting) {
        port({Effect::tool, turn});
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
    if (p == P::capture && !outbox.empty() && outbox.back().effect == Effect::listen_close) {
        return;
    }
    if (e.action == A::close_input && p == P::capture) {
        emit({Effect::listen_close, turn, tx.up}, port);
    }
    if ((e.action == A::drain && p == P::draining) ||
        (e.action == A::progress && (p == P::playing || p == P::draining))) {
        tx.played = e.played;
        emit({e.action == A::drain ? Effect::playout : Effect::progress, turn, tx.last, e.played},
             port);
    }
    if (e.action == A::callback && session == e.sid && turn == e.turn) {
        if (p == P::capture && tx.up == e.stream && cookie == e.token) {
            emit({Effect::upload, turn, tx.up}, port);
        }
        if ((p == P::playing || p == P::draining) && tx.last == e.stream) {
            port({Effect::play, turn, tx.last});
        }
    }
}

TurnState LedgerTurn::step(const Input &e, Port &port) {
    result = R::accept;
    const bool live = tx.phase != P::idle && !waiting;
    if (closed) {
        if (e.action == A::reconnect) {
            ++session;
            outbox.clear();
            paused = false;
            closed = queued = waiting = replied = false;
            turn = uploads = down = 0;
            tx = {};
        }
    } else if (e.action == A::block || e.action == A::unblock) {
        paused = e.action == A::block;
        if (!paused) {
            for (const auto &item : outbox) {
                emit(item, port);
            }
            outbox.clear();
        }
    } else if (e.action == A::goodbye && e.sid == session) {
        if (live) {
            port({Effect::fence, turn});
        }
        closed = true;
        outbox.clear();
    } else if (e.action >= A::peer_close && e.action != A::progress) {
        if (!peer(e, port)) {
            if (live) {
                port({Effect::fence, turn});
            }
            result = R::close;
            outbox.clear();
            port({Effect::close, 1002});
            closed = true;
        }
    } else if (live && (e.action == A::abort || e.action == A::blocked_abort)) {
        port({Effect::fence, turn});
        outbox.clear();
        if (e.action == A::abort) {
            emit({Effect::cancel, turn}, port);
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
