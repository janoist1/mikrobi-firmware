#include "mikrobi/app/link.hpp"

#include <algorithm>
#include <type_traits>
#include <variant>

#include "mikrobi/contract/contract.hpp"

// Another part of Link: what the turn owner decided, and the writer that carries it out.

namespace mikrobi::app {
using session::Effect;
using session::Phase;
using session::Result;
using wire::Sender;

namespace {
bool urgent(wss::Kind kind) noexcept {
    return kind == wss::Kind::cancel || kind == wss::Kind::cancelled;
}
bool opener(wss::Kind kind) noexcept {
    return kind == wss::Kind::turn_open || kind == wss::Kind::stream_open;
}
Line::Kind mirrored(const wss::Kind kind, std::uint32_t stream) noexcept {
    switch (kind) {
    case wss::Kind::media:
        return Line::Kind::media;
    case wss::Kind::cancel:
        return Line::Kind::cancel;
    case wss::Kind::cancelled:
        return Line::Kind::cancelled;
    case wss::Kind::upload:
        return Line::Kind::upload;
    default:
        return stream != 0 ? Line::Kind::upload : Line::Kind::control;
    }
}
bool live(Phase phase) noexcept {
    return phase != Phase::idle && phase != Phase::queued && phase != Phase::waiting;
}
struct Ending {
    const char *name;
    std::uint32_t Link::Counts::*count;
    diag::Outcome outcome;
};
Ending ending_of(wire::Text outcome) noexcept {
    using Counts = Link::Counts;
    using diag::Outcome;
    return outcome == "ok"        ? Ending{"turn_ok", &Counts::completed, Outcome::ok}
           : outcome == "empty"   ? Ending{"turn_empty", &Counts::empty, Outcome::empty}
           : outcome == "busy"    ? Ending{"turn_busy", &Counts::busy, Outcome::busy}
           : outcome == "expired" ? Ending{"turn_expired", &Counts::expired, Outcome::expired}
                                  : Ending{"turn_failed", &Counts::failed, Outcome::failed};
}
} // namespace

// Turn actions.

Result Link::step(const session::Input &input, std::uint64_t detected_us,
                  const wire::Event *event) noexcept {
    detected_us_ = detected_us;
    const bool was_online = online();
    const bool was_live = live(turn_.state().phase);
    const bool advised = advice_.has_value();
    const auto actions = turn_.step(now(), input);
    for (std::size_t i = 0; i < actions.size; ++i) {
        apply(actions.items[i], event);
    }
    if (was_online && !online()) {
        counts_.broken += was_live && !stopping_us_ ? 1U : 0U;
        ended();
        return actions.result;
    }
    if (violation_) {
        const auto status = *violation_;
        violation_.reset();
        step(session::Rejected{turn_.tag(), status, detected_us}, detected_us);
    }
    if (fault_) {
        const auto cause = *fault_;
        fault_.reset();
        abort_turn(cause, detected_us);
    }
    if (advised && (stopping_us_ || turn_.state().phase != Phase::idle)) {
        advice_.reset(); // Something else has begun in the meantime.
    }
    if (advice_) {
        listen_on(detected_us);
    }
    return actions.result;
}

// In a conversation the turns follow each other without a pause. So a tuning that waits for the end
// of the turn comes here, between two of them.
void Link::listen_on(std::uint64_t detected_us) noexcept {
    if (tools_ != nullptr && tools_->waits() && now() < advice_due_us_) {
        return; // The next step looks again.
    }
    const auto advice = *advice_;
    advice_.reset();
    begin_marks(diag::Origin::resume);
    voice_.arm_resume();
    doubtful_ = false;
    stopped_ = false;
    resuming_ =
        step(session::Start{advice, session::Origin::resume}, detected_us) == Result::accept;
}

void Link::apply(const session::Action &action, const wire::Event *event) noexcept {
    switch (action.effect) {
    case Effect::open:
        return apply_open(action);
    case Effect::upload:
        return apply_upload(action);
    case Effect::stop:
        return apply_stop(action);
    case Effect::withdraw:
        return apply_withdraw(action);
    case Effect::transcript:
    case Effect::begin:
    case Effect::retire:
    case Effect::receive:
    case Effect::cue:
    case Effect::play:
    case Effect::end:
    case Effect::complete:
        return apply_reply(action, event);
    case Effect::call:
        return take_call(event);
    default:
        return apply_control(action);
    }
}

void Link::apply_open(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    const auto &open = std::get<wire::ListenOpen>(action.detail);
    [[maybe_unused]] const auto status = streams_.open(Sender::device, tag.turn, tag.stream,
                                                       open.pre_samples, open.mode == "manual");
    MIKROBI_ENSURE(status == wire::Status::accept);
    voice_.upload(tag.stream);
    opening_.reset();
    limit_ = false;
    packets_sent_ = line_.packets_sent();
    mark(diag::Event::listen_started);
    ++counts_.uploads;
    note("listen_open", tag.turn, tag.stream, open.pre_samples);
    send(open.origin == "wake" ? wss::Kind::stream_open : wss::Kind::turn_open,
         {sid_, tag.turn, tag.stream, open});
}

// capture() has checked the writer, so the packet goes straight to the client.
void Link::apply_upload(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    wire::Frame frame;
    [[maybe_unused]] const auto status = streams_.packet(Sender::device, packet_.text(), frame);
    MIKROBI_ENSURE(status == wire::Status::accept);
    if (client_.enqueue(tag.generation, wss::Kind::media, packet_.text(), tag.turn) !=
        hal::Status::ok) {
        fault_ = session::Cause::backpressure;
        return;
    }
    line_.expect({Line::Kind::media, tag.turn, packet_.size});
    queued_ = true;
    ++counts_.packets_up;
}

void Link::apply_stop(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    const auto &close = std::get<wire::ListenClose>(action.detail);
    [[maybe_unused]] const auto status =
        streams_.close(Sender::device, tag.turn, tag.stream, close);
    MIKROBI_ENSURE(status == wire::Status::accept);
    voice_.close_upload();
    ++counts_.questions;
    note("listen_stop", tag.turn, tag.stream, close.samples);
    note_level(tag.turn, tag.stream);
    send(wss::Kind::upload, {sid_, tag.turn, tag.stream, close});
}

void Link::apply_withdraw(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    const auto &close = std::get<wire::ListenClose>(action.detail);
    marker_.endpoint({detected_us_});
    voice_.close_upload();
    counts_.questions += close.reason != "timeout" ? 1U : 0U;
    purge(tag.turn, true);
    const auto status = streams_.close(Sender::server, tag.turn, tag.stream, close);
    if (wire::close_code(status) != 0) {
        violation_ = status;
    }
    note("listen_closed", tag.turn, tag.stream, close.samples);
    note_level(tag.turn, tag.stream);
}

void Link::note_level(std::uint32_t turn, std::uint32_t stream) noexcept {
    const auto level = voice_.level();
    note("speech_peak", turn, stream, level.peak);
    note("speech_rms", turn, stream, level.rms);
    note("speech_clips", turn, stream, level.clips);
}

void Link::apply_reply(const session::Action &action, const wire::Event *event) noexcept {
    const auto &tag = action.tag;
    switch (action.effect) {
    case Effect::transcript:
        ++counts_.transcripts;
        note("transcript", tag.turn);
        break;
    case Effect::begin:
        if (const auto status = streams_.open(Sender::server, tag.turn, tag.stream);
            status != wire::Status::accept) {
            violation_ = status;
        } else if (voice_.begin(tag.stream) != hal::Status::ok) {
            fault_ = session::Cause::backpressure;
        }
        note("reply", tag.turn, tag.stream);
        break;
    case Effect::retire: {
        [[maybe_unused]] const auto status =
            streams_.open(Sender::server, tag.turn, tag.stream, 0, false, true);
        MIKROBI_ENSURE(status == wire::Status::discard);
        break;
    }
    case Effect::receive:
        receive_ = true;
        break;
    case Effect::end:
        if (!event || voice_.end(std::get<wire::MediaEnd>(event->body)) != hal::Status::ok) {
            fault_ = session::Cause::media_gap;
        }
        break;
    case Effect::complete: {
        // Turn completes only on the turn_end of the server.
        const auto *end = event ? std::get_if<wire::TurnEnd>(&event->body) : nullptr;
        const auto next = turn_.state().next;
        const auto ending = ending_of(end ? end->outcome : "failed");
        ++(counts_.*ending.count);
        marker_.finish(ending.outcome);
        note(ending.name, tag.turn, 0, static_cast<int>(next));
        if (config_.follow && !stopping_us_ && next == session::Next::listen) {
            advice_ = tag;
            advice_due_us_ = now() + retune_us;
        }
        break;
    }
    default: // A cue only changes the expression, which FW-025 owns. playback() has seen the play.
        break;
    }
}

void Link::apply_control(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    switch (action.effect) {
    case Effect::reserve:
    case Effect::greeting:
        ++(detected_ ? counts_.detector_wakes : counts_.scripted_wakes);
        note(detected_ ? "wake" : "wake_scripted", tag.turn);
        send(wss::Kind::turn_open, {tag.generation, tag.turn}, action.detail);
        break;
    case Effect::report: {
        const auto &report = std::get<wire::Playout>(action.detail);
        [[maybe_unused]] const auto status = streams_.playout(tag.turn, tag.stream, report);
        MIKROBI_ENSURE(status == wire::Status::accept);
        if (report.drained) {
            note("drained", tag.turn, tag.stream, report.played);
        }
        send(wss::Kind::control, tag, action.detail);
        break;
    }
    case Effect::fence:
        marker_.mark(diag::Event::abort_received, {detected_us_});
        streams_.fence();
        voice_.close_upload();
        opening_.reset();
        purge(tag.turn, false);
        mark(diag::Event::abort_turn_fenced);
        marker_.finish(diag::Outcome::cancelled);
        note("fence", tag.turn);
        break;
    case Effect::cancel:
        ++counts_.cancels;
        cancelled_ = tag.turn;
        if (const auto why = std::get<wire::Cancel>(action.detail).reason;
            why != "button" && why != "shutdown") {
            ++counts_.broken;
        }
        cancel_tag_ = tag;
        note("cancel", tag.turn);
        send(wss::Kind::cancel, {tag.generation, tag.turn}, action.detail);
        break;
    case Effect::cancelled:
        cancelled_tag_ = tag;
        // Crossed cancels end the same turn. Only the first one says why.
        counts_.broken += cancelled_ != tag.turn ? 1U : 0U;
        send(wss::Kind::cancelled, {tag.generation, tag.turn}, action.detail);
        break;
    case Effect::close:
        close_ = std::get<session::Count>(action.detail);
        if (!*close_) {
            lose(detected_us_);
        }
        break;
    case Effect::speech_lost: // Local feedback, whether or not the writer recovers.
        ++counts_.speech_lost;
        note("speech_lost", tag.turn);
        break;
    case Effect::retry_capture: // The turn is fenced, so the error names none (ERR-3).
        note("retry_capture");
        send(wss::Kind::control, {}, action.detail);
        break;
    default: // No hints or notices are offered. Disconnect has no work of its own.
        break;
    }
}

void Link::ended() noexcept {
    previous_sid_ = sid_;
    marker_.finish(diag::Outcome::failed);
    cancelled_ = sounded_ = 0; // The next session counts from the start again.
    previous_turn_ = turn_.state().settled;
    outbox_.clear();
    opening_.reset();
    voice_.close_upload();
    violation_.reset();
    fault_.reset();
    advice_.reset();
    wanted_.reset();
    announced_ = false;
    if (tools_ != nullptr) {
        tools_->close();
    }
    counts_.disconnects += stopping_us_ ? 0U : 1U; // Our own goodbye is not a loss.
    note("offline", 0, 0, previous_turn_);
}

void Link::abort_turn(session::Cause cause, std::uint64_t detected_us) noexcept {
    const bool queued = turn_.state().phase == Phase::queued;
    step(session::Abort{turn_.tag(), cause, detected_us}, detected_us);
    if (queued) {
        marker_.finish(diag::Outcome::cancelled); // There was no turn yet to fence.
        opening_.reset();
        voice_.close_upload();
    }
}

// Writer.

void Link::send(wss::Kind kind, const wire::Event &event) noexcept {
    std::size_t length = 0;
    [[maybe_unused]] const auto status =
        codec_.encode(Sender::device, context(), event, text_.data(), text_.size(), length);
    MIKROBI_ENSURE(status == wire::Status::accept);
    const auto stream = opener(kind) ? event.stream : 0;
    outbox_.push_back({kind, event.turn, stream, detected_us_, text_.substr(0, length)});
}

// One event on the stack, where every caller would have its own.
void Link::send(wss::Kind kind, session::Tag tag, const session::Detail &detail) noexcept {
    wire::Event event{sid_, tag.turn, tag.stream, {}};
    std::visit(
        [&event](const auto &body) {
            using Part = std::decay_t<decltype(body)>;
            if constexpr (!std::is_same_v<Part, session::Count>) {
                event.body.emplace<Part>(body);
            }
        },
        detail);
    send(kind, event);
}

bool Link::submit(const Message &item) noexcept {
    if (!urgent(item.kind) && line_.controls() >= control_slots) {
        return false;
    }
    detected_us_ = item.detected_us;
    if (urgent(item.kind)) {
        line_.withdraw(item.turn, false);
    }
    const auto status = client_.enqueue(client_.generation(), item.kind, item.text, item.turn,
                                        item.detected_us, item.stream);
    queued_ = true;
    if (status == hal::Status::ok && !abort_) {
        line_.expect({mirrored(item.kind, item.stream), item.turn, item.text.size()});
    } else if (status != hal::Status::ok && status != hal::Status::stale) {
        lose(item.detected_us);
    }
    return true;
}

void Link::flush() noexcept {
    while (online() && !abort_) {
        while (!outbox_.empty() && submit(outbox_.front())) {
            outbox_.pop_front();
        }
        if (blocked_ != outbox_.empty() || abort_) {
            return;
        }
        // An unblocked turn may release what it held back, which goes out in the same pass.
        blocked_ = !blocked_;
        step(session::Writer{turn_.state().generation, blocked_});
    }
}

void Link::purge(std::uint32_t turn, bool upload_only) noexcept {
    const auto matches = [turn, upload_only](const Message &item) {
        const bool upload = item.kind == wss::Kind::upload || item.stream != 0;
        return item.turn == turn && (upload_only ? upload : !urgent(item.kind));
    };
    const bool unopened = std::any_of(outbox_.begin(), outbox_.end(), [&](const Message &item) {
        return matches(item) && opener(item.kind);
    });
    outbox_.erase(std::remove_if(outbox_.begin(), outbox_.end(), matches), outbox_.end());
    if (unopened) {
        turn_open(client_.generation(), turn, wss::OpenResult::withdrawn);
    }
}

} // namespace mikrobi::app
