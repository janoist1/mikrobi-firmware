#include "subjects.hpp"

namespace harness {
using A = Action;
using P = Phase;
using K = Kind;

using R = Turn::Result;
void TurnDevice::write(Attempt a, Port &port) {
    if (!queue.empty() && queue.back().effect == Effect::listen_close &&
        (a.effect == Effect::listen_close ||
         (a.effect == Effect::upload && fault != Fault::upload_after_queued_close))) {
        return;
    }
    if (blocked) {
        queue.push_back(a);
        result = R::queued;
    } else {
        port(a);
    }
}

void TurnDevice::flush(Port &port) {
    blocked = false;
    for (const auto &a : queue) {
        port(a);
        if (a.effect == Effect::listen_close) {
            view.phase = P::thinking;
        }
        if (a.effect == Effect::playout) {
            view.phase = P::reply;
        }
    }
    queue.clear();
}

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
        up = latest = played = 0;
        kind = K::answer;
        settled = endpoint = acknowledged = answered = false;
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
        if (fault != Fault::keep_queue) {
            queue.clear();
        }
        if (fault != Fault::skip_fence) {
            port({Effect::fence, s.turn});
        }
        if (fault == Fault::late_write) {
            delay = 2;
        }
        s.phase = local ? P::waiting : P::idle;
        if (local) {
            write({Effect::cancel, s.turn}, port);
        }
    }
    if (!local && !acknowledged) {
        write({Effect::cancelled, s.turn, latest, played}, port);
        if (fault == Fault::duplicate_ack) {
            write({Effect::cancelled, s.turn, latest, played}, port);
        }
        result = R::accept;
        settled = acknowledged = true;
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
        write({Effect::upload, e.turn, e.stream}, port);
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
    queue.clear();
    result = R::close;
    view.phase = P::closed;
}

void TurnDevice::control(const Input &e, Port &port) {
    auto &s = view;
    const auto a = e.action;
    const bool opener = a == A::answer || a == A::filler;
    if (fault != Fault::ignore_ids) {
        if (!e.turn || e.turn > s.turn || e.sid != s.sid || (a == A::ack && e.stream)) {
            fail(port);
            return;
        }
        if (e.turn != s.turn) {
            result = R::discard;
            if (opener) {
                fail(port);
            }
            return;
        }
    }
    if (a == A::peer_cancel) {
        if (acknowledged) {
            result = R::discard;
            return;
        }
        const bool invalid =
            e.stream && (e.stream % 2 ? e.stream != up
                                      : (e.stream <= base && fault != Fault::older_playback) ||
                                            e.stream > s.playback);
        if (settled || (fault != Fault::unchecked_cancel && invalid)) {
            fail(port);
        } else {
            stop(false, port);
        }
        return;
    }
    const bool waiting = s.phase == P::waiting;
    if (waiting && a != A::ack) {
        result = R::discard;
    }
    auto &phase = waiting ? retired : s.phase;
    if (!waiting && (phase == P::idle || phase == P::queued)) {
        result = R::discard;
        if (opener) {
            fail(port);
        }
        return;
    }
    if (opener) {
        if (settled || phase != P::reply || answered || e.stream != s.playback + 2 ||
            (a == A::answer ? e.kind != kind && !(waiting && fault == Fault::crossed_role) : !up)) {
            fail(port);
            return;
        }
        s.playback += 2;
        if (waiting) {
            if (fault != Fault::crossed_twice) {
                retired = P::idle;
            }
        } else {
            played = 0;
            latest = s.playback;
            answered = a == A::answer;
            s.phase = P::playing;
        }
    } else if (a == A::ack && waiting) {
        settled = true;
        s.phase = P::idle;
    } else if (a == A::peer_close && up && e.stream == up) {
        if (endpoint) {
            result = R::discard;
        } else if (phase == P::capture || phase == P::thinking) {
            if (!waiting) {
                queue.clear();
            }
            endpoint = true;
            phase = P::thinking;
        } else if (!waiting) {
            fail(port);
        }
    } else if (a == A::reply && phase == P::thinking &&
               (e.kind == kind || (up && e.kind == K::story))) {
        kind = e.kind;
        phase = P::reply;
    } else if (a == A::finish && (waiting || phase == P::reply || phase == P::thinking)) {
        if (!waiting) {
            const bool playable = answered && played;
            if ((e.end == End::ok && !playable) ||
                (e.end == End::empty && (phase == P::reply || !up || e.next == Next::sleep)) ||
                (answered && (e.end == End::busy || (e.end == End::expired && !playable))) ||
                (e.next == Next::listen && kind == K::notice)) {
                fail(port);
                return;
            }
        }
        settled = true;
        phase = P::idle;
        answered = false;
    } else if (a == A::cue && !waiting && e.identifier && e.expressions && phase == P::playing &&
               e.stream == latest) {
        if (e.played < played) {
            result = R::discard;
        }
    } else if (a == A::call && !waiting) {
        port({Effect::tool, s.turn});
    } else if (!waiting) {
        if (a != A::end_media || !e.stream || e.stream % 2 || e.stream > s.playback ||
            (phase == P::draining && e.stream == latest)) {
            fail(port);
        } else if (phase == P::playing && e.stream == latest) {
            phase = P::draining;

        } else {
            result = R::discard;
        }
    }
}

TurnState TurnDevice::step(const Input &e, Port &port) {
    auto &s = view;
    const auto a = e.action;
    result = R::accept;
    if (s.phase == P::closed) {
        if (a == A::reconnect) {
            const auto sid = s.sid + 1, token = s.token;
            *this = TurnDevice{fault};
            view.sid = sid;
            view.token = token;
        }
    } else if (a <= A::notify) {
        open(a, port);
    } else if (a == A::block) {
        blocked = true;
    } else if (a == A::unblock) {
        flush(port);
    } else if (a == A::goodbye && e.sid == s.sid) {
        if (s.phase >= P::reserved && s.phase <= P::draining) {
            port({Effect::fence, s.turn});
        }
        queue.clear();
        s.phase = P::closed;
    } else if (a == A::packet) {
        if (!e.stream || e.stream % 2 || e.stream > s.playback) {
            fail(port);
        } else if (s.phase == P::playing && latest == e.stream) {
            port({Effect::receive, s.turn, latest});
        } else {
            result = R::discard;
        }
    } else if (a == A::progress) {
        if (s.phase == P::playing || s.phase == P::draining) {
            played = e.played;
            write({Effect::progress, s.turn, latest, played}, port);
        }
    } else if (a >= A::peer_close) {
        control(e, port);
    } else if (a == A::close_input && s.phase == P::capture) {
        write({Effect::listen_close, s.turn, up}, port);
        if (!blocked) {
            s.phase = P::thinking;
        }
    } else if (a == A::drain && s.phase == P::draining) {
        played = e.played;
        write({Effect::playout, s.turn, latest, played}, port);
        if (!blocked) {
            s.phase = P::reply;
        }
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

} // namespace harness
