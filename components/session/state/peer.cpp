#include "mikrobi/session/turn.hpp"
#include <limits>

namespace mikrobi::session {
using P = Phase;
using E = Effect;
using wire::Text;

bool Turn::owns(Count stream) const noexcept {
    return stream &&
           (stream % 2 ? stream == turn_.up : stream > turn_.base && stream <= state_.playback);
}

void Turn::acknowledge(Count stream, Clock received, Actions &out) noexcept {
    if (turn_.peer_cancel) {
        out.result = Result::discard;
        return;
    }
    if (turn_.peer_done || (stream && !owns(stream))) {
        fatal(out);
        return;
    }
    if (active()) {
        fence(out);
        state_.phase = P::idle;
        state_.settled = state_.turn;
    }
    turn_.peer_cancel = turn_.peer_done = true;
    urgent({E::cancelled, tag(), wire::Cancelled{turn_.latest, turn_.played}}, received, out);
    // The incoming cancel was accepted even if the answer is queued.
    if (out.result == Result::queued) {
        out.result = Result::accept;
    }
}

void Turn::peer(const Peer &message, Actions &out) noexcept {
    const auto &event = message.event;
    const auto &body = event.body;
    const auto *ack = std::get_if<wire::Cancelled>(&body);
    const auto *error = std::get_if<wire::Error>(&body);
    if (event.sid != sid_ || event.turn > state_.turn ||
        (ack && (event.stream || ack->playback_stream || ack->played))) {
        return fatal(out);
    }
    if (ack && awaiting_ && event.turn && message.observed_us.value_or(now_) < sent_at_) {
        out.result = Result::discard;
    } else if (std::holds_alternative<wire::Goodbye>(body) || (error && error->fatal)) {
        disconnect(out, -1);
    } else if (error && (!event.turn || (active() && event.turn == state_.turn))) {
        if (event.stream && (!event.turn || !owns(event.stream))) {
            fatal(out);
        }
    } else if (std::holds_alternative<wire::Job>(body) ||
               std::holds_alternative<wire::JobAck>(body)) {
        // SES-4 permits correlation with any known turn, including retired ones.
        return;
    } else if (std::holds_alternative<wire::Call>(body)) {
        if (event.turn && (event.turn != state_.turn || !active())) {
            out.result = Result::discard;
        } else {
            out.emit({E::call, {state_.generation, event.turn}});
        }
    } else if (!event.turn) {
        fatal(out);
    } else if (event.turn == state_.turn && std::holds_alternative<wire::Cancel>(body)) {
        acknowledge(event.stream, message.observed_us.value_or(now_), out);
    } else if (event.turn != state_.turn || !active()) {
        retired(event, out);
    } else {
        control(event, out);
    }
}

Text Turn::role() const noexcept {
    constexpr Text roles[]{"answer", "story", "greeting", "notice"};
    return roles[static_cast<unsigned>(turn_.kind)];
}

bool Turn::reply(Text kind) noexcept {
    if (turn_.up && kind == "story") {
        turn_.kind = Kind::story;
    }
    return role() == kind;
}

void Turn::begin(Count stream, Text incoming, Actions &out) noexcept {
    const bool crossed = state_.phase == P::waiting;
    const auto phase = crossed ? turn_.crossing : state_.phase;
    const bool filler = incoming == "filler";
    if (phase != P::reply || turn_.answered || turn_.peer_done ||
        (filler ? !turn_.up : role() != incoming) ||
        state_.playback > std::numeric_limits<Count>::max() - 2 || stream != state_.playback + 2) {
        fatal(out);
        return;
    }
    state_.playback = stream;
    if (crossed) {
        // Count the ID for lookup but preserve the last accepted playout report.
        turn_.crossing = P::idle;
        auto burned = tag();
        burned.stream = stream;
        out.emit({E::retire, burned});
        return;
    }
    turn_.latest = stream;
    turn_.played = 0;
    turn_.answered = !filler;
    state_.phase = P::buffering;
    out.emit({E::begin, tag()});
}

void Turn::retired(const wire::Event &event, Actions &out) noexcept {
    out.result = Result::discard;
    const auto *media = std::get_if<wire::MediaBegin>(&event.body);
    if (state_.phase != P::waiting || event.turn != state_.turn) {
        if (media) {
            fatal(out);
        }
        return;
    }
    // Only track what the peer could have committed before it saw our fence.
    if (media) {
        begin(event.stream, media->role, out);
    } else if (std::holds_alternative<wire::Cancelled>(event.body)) {
        if (!awaiting_) {
            // FEN-3 only settles a cancel already committed to the socket.
            return;
        }
        awaiting_ = false;
        turn_.peer_done = true;
        state_.settled = state_.turn;
        state_.phase = P::idle;
        out.result = Result::accept;
    } else if (std::holds_alternative<wire::TurnEnd>(event.body)) {
        turn_.peer_done = true;
        turn_.crossing = P::idle;
    } else if (const auto *close = std::get_if<wire::ListenClose>(&event.body);
               close && turn_.crossing == P::capture && event.stream == turn_.up &&
               (!turn_.manual || close->reason == "timeout")) {
        turn_.crossing = P::thinking;
    } else if (const auto *v = std::get_if<wire::ReplyBegin>(&event.body);
               v && turn_.crossing == P::thinking && reply(v->kind)) {
        turn_.crossing = P::reply;
    }
}

void Turn::endpoint(Count stream, wire::ListenClose close, Actions &out) noexcept {
    if (!turn_.up || stream != turn_.up ||
        (close.reason != "timeout" && (turn_.manual || close.reason != "endpoint"))) {
        return fatal(out);
    }
    if (turn_.endpoint) {
        const auto &first = *turn_.endpoint;
        if (first.reason == close.reason && first.packets == close.packets &&
            first.samples == close.samples) {
            out.result = Result::discard;
        } else {
            fatal(out);
        }
    } else if (turn_.final_text || (state_.phase != P::capture && state_.phase != P::thinking)) {
        fatal(out);
    } else {
        count_ = 0;
        close.reason = close.reason == "timeout" ? "timeout" : "endpoint";
        turn_.endpoint = close;
        auto up = tag();
        up.stream = stream;
        state_.phase = P::thinking;
        out.emit({E::withdraw, up, close});
    }
}

void Turn::finish(const wire::TurnEnd &end, Actions &out) noexcept {
    const bool thinking = state_.phase == P::thinking;
    const bool heard = turn_.answered && turn_.played;
    const auto outcome = end.outcome;
    const bool valid =
        outcome == "failed" || (outcome == "ok" && heard) ||
        (outcome == "busy" && !turn_.answered) ||
        (outcome == "expired" && (!turn_.answered || heard)) ||
        (outcome == "empty" && thinking && turn_.up && !turn_.final_text && end.next != "sleep");
    if (!valid || (!thinking && state_.phase != P::reply) ||
        (turn_.kind == Kind::notice && end.next == "listen")) {
        fatal(out);
        return;
    }
    turn_.peer_done = true;
    state_.phase = P::idle;
    state_.settled = state_.turn;
    state_.next = end.next == "listen"  ? Next::listen
                  : end.next == "sleep" ? Next::sleep
                                        : Next::idle;
    out.emit({E::complete, tag()});
}

void Turn::control(const wire::Event &event, Actions &out) noexcept {
    const auto &body = event.body;
    const auto stream = event.stream;
    const bool downlink =
        std::holds_alternative<wire::MediaEnd>(body) || std::holds_alternative<wire::Cue>(body);
    if (downlink && stream && !(stream % 2) && stream <= state_.playback &&
        !(output() && stream == turn_.latest)) {
        out.result = Result::discard; // Retired stream (IDS-3).
    } else if (const auto *close = std::get_if<wire::ListenClose>(&body)) {
        endpoint(stream, *close, out);
    } else if (const auto *text = std::get_if<wire::Transcript>(&body)) {
        if (!turn_.up || turn_.final_text ||
            (state_.phase != P::thinking && (state_.phase != P::capture || text->final)) ||
            (text->final && text->text.empty())) {
            fatal(out);
        } else {
            turn_.final_text = text->final;
            out.emit({E::transcript, tag()});
        }
    } else if (const auto *v = std::get_if<wire::ReplyBegin>(&body);
               v && state_.phase == P::thinking && reply(v->kind)) {
        state_.phase = P::reply;
    } else if (const auto *media = std::get_if<wire::MediaBegin>(&body)) {
        begin(stream, media->role, out);
    } else if (const auto *end = std::get_if<wire::TurnEnd>(&body)) {
        finish(*end, out);
    } else if (std::holds_alternative<wire::MediaEnd>(body) && output() &&
               state_.phase != P::draining && stream == turn_.latest) {
        state_.phase = P::draining;
        out.emit({E::end, tag()});
    } else if (const auto *cue = std::get_if<wire::Cue>(&body);
               cue && output() && state_.phase != P::draining && stream == turn_.latest) {
        if (cue->sample < turn_.played) {
            out.result = Result::discard;
        } else {
            out.emit({E::cue, tag()});
        }
    } else {
        fatal(out);
    }
}
} // namespace mikrobi::session
