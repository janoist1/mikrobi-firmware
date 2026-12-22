#include "mikrobi/session/turn.hpp"
#include "mikrobi/contract/contract.hpp"

#include <limits>

namespace mikrobi::session {
using P = Phase;
using E = Effect;

namespace {
Clock deadline(Clock start, Clock interval) noexcept {
    constexpr auto last = std::numeric_limits<Clock>::max();
    return start > last - interval ? last : start + interval;
}
} // namespace

bool State::invariant() const noexcept {
    return (!online || generation != 0) && (online || phase == P::idle) &&
           (!upload || upload % 2 == 1) && playback % 2 == 0 && settled <= turn &&
           (phase == P::idle || phase == P::queued || turn > settled) &&
           (phase != P::capture || (token && upload)) && (phase != P::queued || token) &&
           ((phase != P::buffering && phase != P::playing && phase != P::draining) || playback);
}

void Actions::emit(Action action) noexcept {
    MIKROBI_REQUIRE(size < items.size());
    items[size++] = action;
}

Actions Turn::step(Clock now, const Input &input) noexcept {
    MIKROBI_REQUIRE(now >= now_);
    MIKROBI_INVARIANT(state_.invariant());
    const auto previous = state_;
    now_ = now;
    Actions out;
    const auto *done = std::get_if<Written>(&input);
    if (done) {
        written(*done, out);
    }
    const auto write_by = write_deadline();
    const auto observed =
        done && out.result == Result::accept ? done->completed_us : observation(input);
    const auto checked_at = observed > now ? now : observed;
    if ((write_by && now >= *write_by) ||
        (awaiting_ && checked_at >= deadline(written_at_, ack_limit_us))) {
        disconnect(out, 0);
    } else if (observed > now) {
        out.result = Result::discard;
    } else if (!done) {
        dispatch(input, out);
    }
    MIKROBI_ENSURE(state_.token >= previous.token);
    MIKROBI_ENSURE(state_.generation > previous.generation ||
                   (state_.turn >= previous.turn && state_.upload >= previous.upload &&
                    state_.playback >= previous.playback));
    MIKROBI_ENSURE(state_.phase != P::capture || turn_.up == state_.upload);
    MIKROBI_ENSURE(!output() || turn_.latest == state_.playback);
    MIKROBI_ENSURE(!count_ || (blocked_ && state_.online));
    MIKROBI_ENSURE(!awaiting_ || (state_.phase == P::waiting && !cancel_write_));
    MIKROBI_ENSURE(!cancel_write_ || state_.phase == P::waiting);
    MIKROBI_ENSURE(!answer_write_ || (state_.online && !active()));
    MIKROBI_INVARIANT(state_.invariant());
    return out;
}

bool Turn::active() const noexcept {
    return state_.phase != P::idle && state_.phase != P::queued && state_.phase != P::waiting;
}
bool Turn::output() const noexcept {
    return state_.phase == P::buffering || state_.phase == P::playing ||
           state_.phase == P::draining;
}

Tag Turn::tag() const noexcept {
    const auto stream = output() ? turn_.latest : state_.phase == P::capture ? turn_.up : 0;
    return {state_.generation, state_.turn, stream, state_.token};
}
bool Turn::matches(Tag key) const noexcept {
    const auto live = tag();
    return key.generation == live.generation && key.turn == live.turn &&
           key.stream == live.stream && (output() || key.token == live.token);
}

bool Turn::targets(const Abort &abort) const noexcept {
    const bool intent = abort.cause == Cause::button || abort.cause == Cause::superseded ||
                        abort.cause == Cause::shutdown;
    if (!intent || !active()) {
        return matches(abort.tag);
    }
    // A tag taken while the start was queued still names the turn before it.
    const auto &key = abort.tag;
    const bool queued = turn_.start && key.token == turn_.start && key.turn == state_.turn - 1;
    return key.generation == state_.generation && (key.turn == state_.turn || queued);
}

Clock Turn::observation(const Input &input) const noexcept {
    if (const auto *packet = std::get_if<Packet>(&input);
        packet && packet->generation == state_.generation) {
        return packet->observed_us.value_or(now_);
    }
    if (const auto *rejected_frame = std::get_if<Rejected>(&input);
        rejected_frame && rejected_frame->tag.generation == state_.generation &&
        rejected_frame->status == wire::Status::discard) {
        return rejected_frame->detected_us.value_or(now_);
    }
    const auto *message = std::get_if<Peer>(&input);
    if (!message || message->generation != state_.generation || message->event.sid != sid_ ||
        message->event.turn > state_.turn) {
        return now_;
    }
    // A prior frame in the same receive batch cannot time out an answer
    // observed just behind it. The owner polls after draining the batch.
    return message->observed_us.value_or(now_);
}

std::optional<Clock> Turn::write_deadline() const noexcept {
    if (cancel_write_ && (!answer_write_ || cancel_write_->trigger < answer_write_->trigger)) {
        return cancel_write_->trigger;
    }
    if (answer_write_) {
        return answer_write_->trigger;
    }
    return std::nullopt;
}

std::optional<Clock> Turn::next_deadline() const noexcept {
    auto next = write_deadline();
    if (awaiting_) {
        const auto answer_by = deadline(written_at_, ack_limit_us);
        if (!next || answer_by < *next) {
            next = answer_by;
        }
    }
    return next;
}

void Turn::fence(Actions &out) noexcept {
    const auto key = tag();
    const bool playing = output();
    count_ = 0;
    turn_.crossing = state_.phase;
    state_.phase = P::waiting;
    if (playing) {
        const auto final_count = speaker_->mute(key, turn_.played);
        MIKROBI_ENSURE(final_count >= turn_.played);
        turn_.played = final_count;
    }
    out.emit({E::fence, tag()});
}

void Turn::disconnect(Actions &out, int code) noexcept {
    if (active()) {
        fence(out);
    }
    count_ = 0;
    cancel_write_.reset();
    answer_write_.reset();
    awaiting_ = blocked_ = state_.online = false;
    state_.phase = P::idle;
    state_.next = Next::idle;
    sid_ = {};
    if (code < 0) {
        out.emit({E::disconnect, tag()});
    } else {
        out.emit({E::close, tag(), static_cast<Count>(code)});
        out.result = Result::close;
    }
}
void Turn::fatal(Actions &out) noexcept { disconnect(out, 1002); }

void Turn::cancel(wire::Text reason, Clock detected, Actions &out) noexcept {
    if (detected > now_) {
        out.result = Result::discard;
    } else if (state_.phase == P::queued) {
        state_.phase = P::idle;
    } else if (active()) {
        const bool lost_speech =
            reason == "backpressure" && (state_.phase == P::reserved || state_.phase == P::capture);
        fence(out);
        if (lost_speech && now_ < deadline(detected, local_trigger_us)) {
            // The fence freed the queue. ERR-3 must not name the retired turn.
            write({E::retry_capture, {state_.generation}, wire::Error{"retry_capture", false, {}}},
                  out);
        }
        urgent({E::cancel, tag(), wire::Cancel{reason}}, detected, out);
    }
}

void Turn::urgent(Action action, Clock received, Actions &out) noexcept {
    const auto trigger = deadline(received, local_trigger_us);
    if (now_ >= trigger) {
        return disconnect(out, 0);
    }
    auto &flight = action.effect == E::cancel ? cancel_write_ : answer_write_;
    MIKROBI_REQUIRE(!flight);
    flight = Control{action.tag, trigger};
    write(action, out);
}

void Turn::written(const Written &event, Actions &out) noexcept {
    const bool is_cancel = event.effect == E::cancel;
    auto &flight = is_cancel ? cancel_write_ : answer_write_;
    const auto &key = event.tag;
    if ((!is_cancel && (event.effect != E::cancelled || cancel_write_)) || !flight ||
        !flight->published || event.completed_us < *flight->published ||
        event.completed_us > deadline(flight->trigger, local_margin_us) ||
        event.completed_us > now_ || key.generation != flight->tag.generation ||
        key.turn != flight->tag.turn || key.stream != flight->tag.stream ||
        key.token != flight->tag.token) {
        out.result = Result::discard;
        return;
    }
    flight.reset();
    if (is_cancel) {
        written_at_ = event.completed_us;
        awaiting_ = true;
    }
}

void Turn::publish(Action action, Actions &out) noexcept {
    switch (action.effect) {
    case E::cancel:
        cancel_write_->published = now_;
        break;
    case E::cancelled:
        answer_write_->published = now_;
        break;
    case E::stop:
        state_.phase = P::thinking;
        break;
    case E::report:
        if (std::get<wire::Playout>(action.detail).drained) {
            state_.phase = P::reply;
        }
        break;
    default:
        break;
    }
    out.emit(action);
}

void Turn::write(Action action, Actions &out) noexcept {
    if (!blocked_) {
        publish(action, out);
        return;
    }
    if (count_ == pending_.size() || (action.effect == E::upload && count_ >= capacity_)) {
        cancel("backpressure", now_, out);
        return;
    }
    pending_[count_++] = action;
    out.result = Result::queued;
}

void Turn::dispatch(const Input &input, Actions &out) noexcept {
    if (!state_.online) {
        const auto *c = std::get_if<Connected>(&input);
        if (c && c->generation > state_.generation && !c->sid.empty() &&
            (c->up_ms == 20 || c->up_ms == 40 || c->up_ms == 60)) {
            state_ = {P::idle, true, c->generation, state_.token};
            sid_ = c->sid;
            capacity_ = 200 / c->up_ms;
            turn_ = {};
        }
        return;
    }
    const auto current = state_.generation;
    if (const auto *link = std::get_if<Disconnected>(&input)) {
        if (link->generation == current) {
            disconnect(out, -1);
        }
    } else if (const auto *writer = std::get_if<Writer>(&input)) {
        if (writer->generation != current) {
            return;
        }
        blocked_ = writer->blocked;
        if (!blocked_) {
            for (std::size_t i = 0; i < count_; ++i) {
                publish(pending_[i], out);
            }
            count_ = 0;
        }
    } else if (const auto *event = std::get_if<Peer>(&input)) {
        if (event->generation == current) {
            peer(*event, out);
        }
    } else if (const auto *error = std::get_if<Rejected>(&input)) {
        rejected(*error, out);
    } else {
        local(input, out);
    }
}

void Turn::rejected(const Rejected &event, Actions &out) noexcept {
    if (event.tag.generation != state_.generation || event.status == wire::Status::discard) {
        out.result = Result::discard;
    } else if (event.status == wire::Status::media_gap) {
        if (matches(event.tag) && (output() || state_.phase == P::capture)) {
            cancel("media_gap", event.detected_us.value_or(now_), out);
        } else {
            out.result = Result::discard;
        }
    } else if (const int code = wire::close_code(event.status)) {
        disconnect(out, code);
    }
}

void Turn::start(const Input &input, Actions &out) noexcept {
    const auto *request = std::get_if<Start>(&input);
    const auto *wake = std::get_if<Wake>(&input);
    const bool opens = wake || std::holds_alternative<Notice>(input);
    if (state_.phase != P::idle) {
        // Resume advice belongs to a completed turn, so a cancelled one has none.
        if (state_.phase == P::waiting &&
            (opens || (request && request->origin == Origin::button))) {
            out.result = Result::retry;
        }
        return;
    }
    if (request) {
        if (request->origin == Origin::resume &&
            (state_.next != Next::listen || !matches(request->advice))) {
            return;
        }
        if (state_.token == std::numeric_limits<Clock>::max()) {
            return;
        }
        origin_ = request->origin;
        state_.next = Next::idle;
        state_.phase = P::queued;
        ++state_.token;
        return;
    }
    if (!opens) {
        return;
    }
    if (blocked_ || answer_write_) {
        out.result = Result::retry;
        return;
    }
    if (state_.turn == std::numeric_limits<Count>::max()) {
        disconnect(out, 0);
        return;
    }
    ++state_.turn;
    turn_ = {};
    turn_.base = state_.playback;
    state_.next = Next::idle;
    state_.phase = P::thinking;
    if (wake) {
        constexpr wire::Text names[]{"model_a", "model_b", "button"};
        const wire::WakeEvent event{names[static_cast<unsigned>(wake->detector)], wake->greeting};
        state_.phase = wake->greeting ? P::thinking : P::reserved;
        turn_.kind = wake->greeting ? Kind::greeting : Kind::answer;
        out.emit({wake->greeting ? E::greeting : E::reserve, tag(), event});
    } else {
        turn_.kind = Kind::notice;
        out.emit({E::notice, tag()});
    }
}

void Turn::commit(const Commit &open, Actions &out) noexcept {
    const bool wake = state_.phase == P::reserved;
    if ((!wake && state_.phase != P::queued) || !matches(open.tag) || !open.tail_clear ||
        open.pre_samples > 8000) {
        return;
    }
    if (blocked_ || answer_write_) {
        out.result = Result::retry;
        return;
    }
    constexpr auto max_id = std::numeric_limits<Count>::max();
    if (state_.upload > max_id - 2 || (!wake && state_.turn == max_id) ||
        (wake && state_.token == std::numeric_limits<Clock>::max())) {
        disconnect(out, 0);
        return;
    }
    if (wake) {
        ++state_.token;
    } else {
        ++state_.turn;
        turn_ = {};
        turn_.base = state_.playback;
        turn_.start = state_.token;
    }
    state_.upload = state_.upload ? state_.upload + 2 : 1;
    turn_.up = state_.upload;
    turn_.manual = open.manual;
    state_.phase = P::capture;
    const auto origin = wake ? "wake" : origin_ == Origin::resume ? "resume" : "button";
    out.emit({E::open, tag(),
              wire::ListenOpen{origin, open.manual ? "manual" : "auto", open.pre_samples}});
}

void Turn::report(const Report &event, Actions &out) noexcept {
    const auto &v = event.report;
    if (!output() || !matches(event.tag) || v.played < turn_.played ||
        (v.drained && state_.phase != P::draining)) {
        return;
    }
    turn_.played = v.played;
    write({E::report, tag(), v}, out);
}

void Turn::local(const Input &input, Actions &out) noexcept {
    if (const auto *abort = std::get_if<Abort>(&input)) {
        constexpr wire::Text reasons[]{"button",       "superseded", "timeout",
                                       "backpressure", "media_gap",  "shutdown"};
        if (targets(*abort)) {
            cancel(reasons[static_cast<unsigned>(abort->cause)], abort->detected_us.value_or(now_),
                   out);
        }
    } else if (const auto *open = std::get_if<Commit>(&input)) {
        commit(*open, out);
    } else if (const auto *packet = std::get_if<Packet>(&input)) {
        const auto id = packet->header.stream;
        if (packet->generation != state_.generation) {
            return;
        }
        if (!id || id % 2 || id > state_.playback) {
            fatal(out);
        } else if (output() && state_.phase != P::draining && id == turn_.latest) {
            out.emit({E::receive, tag()});
        } else {
            out.result = Result::discard;
        }
    } else if (state_.phase == P::capture) {
        capture(input, out);
    } else if (output()) {
        playback(input, out);
    } else {
        start(input, out);
    }
}

void Turn::capture(const Input &input, Actions &out) noexcept {
    if (count_ && pending_[count_ - 1].effect == E::stop) {
        return;
    }
    if (const auto *stop = std::get_if<Stop>(&input); stop && matches(stop->tag)) {
        write({E::stop, tag(),
               wire::ListenClose{stop->limit ? "limit" : "stop", stop->packets, stop->samples}},
              out);
    } else if (const auto *upload = std::get_if<Upload>(&input); upload && matches(upload->tag)) {
        write({E::upload, tag(), upload->slot}, out);
    } else if (const auto *vad = std::get_if<Vad>(&input); vad && matches(vad->tag) && !blocked_) {
        out.emit({E::hint, tag(), vad->hint});
    }
}

void Turn::playback(const Input &input, Actions &out) noexcept {
    if (count_ && std::get<wire::Playout>(pending_[count_ - 1].detail).drained) {
        return;
    }
    if (const auto *v = std::get_if<Report>(&input)) {
        report(*v, out);
    } else if (const auto *progress = std::get_if<Rendered>(&input);
               progress && matches(progress->tag)) {
        if (progress->played > turn_.played) {
            turn_.played = progress->played;
        }
    } else if (const auto *play = std::get_if<Play>(&input); play && matches(play->tag)) {
        if (state_.phase == P::buffering) {
            state_.phase = P::playing;
        }
        out.emit({E::play, tag(), play->slot});
    }
}
} // namespace mikrobi::session
