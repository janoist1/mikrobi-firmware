#include "link.hpp"

#include <algorithm>
#include <type_traits>
#include <variant>

#include "mikrobi/contract/contract.hpp"

// The other half of Link: what the turn owner decided, and the writer that carries it out.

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
} // namespace

// Turn actions.

Result Link::step(const session::Input &input, std::uint64_t detected_us,
                  const wire::Event *event) noexcept {
    detected_us_ = detected_us;
    const bool was_online = online();
    const auto actions = turn_.step(now(), input);
    for (std::size_t i = 0; i < actions.size; ++i) {
        apply(actions.items[i], event);
    }
    if (was_online && !online()) {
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
    if (advice_) {
        const auto advice = *advice_;
        advice_.reset();
        media_.arm(true);
        step(session::Start{session::Origin::resume, advice}, detected_us);
    }
    return actions.result;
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
        return apply_reply(action, event);
    default:
        return apply_control(action);
    }
}

void Link::apply_open(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    const auto &open = std::get<wire::ListenOpen>(action.detail);
    const auto status = streams_.open(Sender::device, tag.turn, tag.stream, open.pre_samples,
                                      open.mode == "manual");
    MIKROBI_ENSURE(status == wire::Status::accept);
    media_.upload(tag.stream);
    opening_.reset();
    limit_ = false;
    ++counts_.uploads;
    note("listen_open", tag.turn, tag.stream, open.pre_samples);
    send(open.origin == "wake" ? wss::Kind::stream_open : wss::Kind::turn_open,
         {sid_, tag.turn, tag.stream, open});
}

// capture() has checked the writer, so the packet goes straight to the client.
void Link::apply_upload(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    wire::Frame frame;
    const auto status = streams_.packet(Sender::device, packet_.text(), frame);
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
    const auto status = streams_.close(Sender::device, tag.turn, tag.stream, close);
    MIKROBI_ENSURE(status == wire::Status::accept);
    media_.close_upload();
    note("listen_stop", tag.turn, tag.stream, close.samples);
    send(wss::Kind::upload, {sid_, tag.turn, tag.stream, close});
}

void Link::apply_withdraw(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    const auto &close = std::get<wire::ListenClose>(action.detail);
    media_.close_upload();
    purge(tag.turn, true);
    const auto status = streams_.close(Sender::server, tag.turn, tag.stream, close);
    if (wire::close_code(status) != 0) {
        violation_ = status;
    }
    note("listen_closed", tag.turn, tag.stream, close.samples);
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
        } else if (media_.begin(tag.stream) != hal::Status::ok) {
            fault_ = session::Cause::backpressure;
        }
        note("reply", tag.turn, tag.stream);
        break;
    case Effect::retire: {
        const auto status = streams_.open(Sender::server, tag.turn, tag.stream, 0, false, true);
        MIKROBI_ENSURE(status == wire::Status::discard);
        break;
    }
    case Effect::receive:
        receive_ = true;
        break;
    case Effect::end:
        if (!event || media_.end(std::get<wire::MediaEnd>(event->body)) != hal::Status::ok) {
            fault_ = session::Cause::media_gap;
        }
        break;
    case Effect::play:
        note("play", tag.turn, tag.stream);
        break;
    default: // A cue only changes the expression, which FW-025 owns.
        break;
    }
}

void Link::apply_control(const session::Action &action) noexcept {
    const auto &tag = action.tag;
    switch (action.effect) {
    case Effect::reserve:
    case Effect::greeting:
        ++counts_.scripted_wakes;
        note("wake_scripted", tag.turn);
        send(wss::Kind::turn_open, {sid_, tag.turn, 0, std::get<wire::WakeEvent>(action.detail)});
        break;
    case Effect::report: {
        const auto &report = std::get<wire::Playout>(action.detail);
        const auto status = streams_.playout(tag.turn, tag.stream, report);
        MIKROBI_ENSURE(status == wire::Status::accept);
        if (report.drained) {
            note("drained", tag.turn, tag.stream, report.played);
        }
        send(wss::Kind::control, {sid_, tag.turn, tag.stream, report});
        break;
    }
    case Effect::complete:
        ++counts_.completed;
        note("complete", tag.turn, 0, static_cast<int>(turn_.state().next));
        if (config_.follow && !stopping_us_ && turn_.state().next == session::Next::listen) {
            advice_ = tag;
        }
        break;
    case Effect::fence:
        streams_.fence();
        media_.close_upload();
        opening_.reset();
        purge(tag.turn, false);
        note("fence", tag.turn);
        break;
    case Effect::cancel:
        ++counts_.cancels;
        cancel_tag_ = tag;
        note("cancel", tag.turn);
        send(wss::Kind::cancel, {sid_, tag.turn, 0, std::get<wire::Cancel>(action.detail)});
        break;
    case Effect::cancelled:
        cancelled_tag_ = tag;
        send(wss::Kind::cancelled, {sid_, tag.turn, 0, std::get<wire::Cancelled>(action.detail)});
        break;
    case Effect::close:
        close_ = std::get<session::Count>(action.detail);
        counts_.last_close = *close_;
        if (!*close_) {
            lose(detected_us_);
        }
        break;
    default: // No tools, hints or notices are offered. Disconnect has no work of its own.
        std::visit([this](const auto &detail) { session_error(detail); }, action.detail);
        break;
    }
}

// FW-020 at 84b1412 adds the effect retry_capture with a wire::Error. This base has neither, so the
// overload is picked by type and starts to work once the header brings it.
template <class Detail> void Link::session_error(const Detail &detail) noexcept {
    if constexpr (std::is_same_v<Detail, wire::Error>) {
        note("retry_capture");
        send(wss::Kind::control, {sid_, 0, 0, detail});
    } else {
        static_cast<void>(detail);
    }
}

void Link::ended() noexcept {
    previous_sid_ = sid_;
    previous_turn_ = turn_.state().settled;
    outbox_.clear();
    opening_.reset();
    media_.close_upload();
    violation_.reset();
    fault_.reset();
    advice_.reset();
    wanted_.reset();
    counts_.disconnects += stopping_us_ ? 0U : 1U; // Our own goodbye is not a loss.
    note("offline", 0, 0, previous_turn_);
}

void Link::abort_turn(session::Cause cause, std::uint64_t detected_us) noexcept {
    const bool queued = turn_.state().phase == Phase::queued;
    step(session::Abort{turn_.tag(), cause, detected_us}, detected_us);
    if (queued) {
        opening_.reset();
        media_.close_upload();
    }
}

// Writer.

void Link::send(wss::Kind kind, const wire::Event &event) noexcept {
    std::size_t written = 0;
    const auto status = codec_.encode(Sender::device, {"sim", sid_, &caps_}, event, text_.data(),
                                      text_.size(), written);
    MIKROBI_ENSURE(status == wire::Status::accept);
    const auto stream = opener(kind) ? event.stream : 0;
    outbox_.push_back({kind, event.turn, stream, detected_us_, text_.substr(0, written)});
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
    while (online() && !abort_ && !outbox_.empty() && submit(outbox_.front())) {
        outbox_.pop_front();
    }
    if (online() && blocked_ == outbox_.empty()) {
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

void Link::settle_writes(std::uint64_t order) noexcept {
    while (const auto written = line_.take_written(order)) {
        const bool ours = written->kind == Line::Kind::cancel;
        step(session::Written{ours ? cancel_tag_ : cancelled_tag_,
                              ours ? Effect::cancel : Effect::cancelled, written->at_us});
    }
}

} // namespace mikrobi::app
