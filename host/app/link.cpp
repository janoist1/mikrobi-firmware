#include "link.hpp"

#include <algorithm>
#include <utility>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::app {
using session::Effect;
using session::Phase;
using session::Result;
using wire::Sender;

namespace {
constexpr std::uint64_t second_us = 1'000'000;
constexpr std::uint64_t goodbye_us = second_us / 2;
// PROTOCOL.md: at most 30 s of capture, 30 s to the first reply audio and 10 min per stream.
// The capture ends early enough for the 200 ms that may still wait in the history.
constexpr wire::Count capture_limit = 16'000 * 30 - 16'000 / 2;
constexpr std::uint64_t reply_limit_us = 30 * second_us;
constexpr std::uint64_t stream_limit_us = 600 * second_us;
constexpr unsigned media_slots = 3;

bool outputs(Phase phase) noexcept {
    return phase == Phase::buffering || phase == Phase::playing || phase == Phase::draining;
}
} // namespace

Link::Link(const Ports &ports, Config config, Random random)
    : clock_(ports.clock), media_(ports.media), observer_(ports.observer),
      config_(std::move(config)), random_(std::move(random)),
      line_(ports.network, ports.clock, ports.tx.data),
      client_(line_, ports.clock, *this, config_.endpoint, ports.tx, ports.rx) {}

bool Link::random(std::uint8_t *out, std::size_t length) noexcept { return random_(out, length); }

void Link::note(const char *name, std::uint32_t turn, std::uint32_t stream,
                std::int64_t value) noexcept {
    observer_.note({now(), name, turn, stream, value});
}

// Negotiation.

wss::Bytes Link::hello() noexcept {
    offer_ = {};
    offer_.board = "sim";
    offer_.build = config_.build;
    offer_.up = config_.up_ms;
    offer_.down = config_.down_ms;
    if (config_.resume) {
        offer_.caps.items[offer_.caps.size++] = "resume";
        if (!previous_sid_.empty()) {
            offer_.resume = wire::Resume{previous_sid_, previous_turn_, {}};
        }
    }
    std::size_t length = 0;
    const auto status = codec_.encode(Sender::device, {"sim", {}}, {{}, 0, 0, offer_}, text_.data(),
                                      text_.size(), length);
    MIKROBI_ENSURE(status == wire::Status::accept);
    return {text_.data(), length};
}

wss::Decision Link::terminal(const wire::Event &event) noexcept {
    const auto *error = std::get_if<wire::Error>(&event.body);
    if (!error) {
        return {wss::Action::retry, 1000};
    }
    if (error->code == "overload") {
        return {wss::Action::retry, 1013, error->retry_ms.value_or(0)};
    }
    const auto code = error->code == "policy" ? 1008U : error->code == "too_large" ? 1009U : 1002U;
    return refuse(code, error->code == "unsupported_profile");
}

// A broken message ends the session, and a new one may work. Only a refused identity or profile
// needs a person first.
wss::Decision Link::refuse(std::uint32_t code, bool profile) noexcept {
    return {code == 1008 || profile ? wss::Action::deny : wss::Action::retry,
            static_cast<std::uint16_t>(code)};
}

wss::Decision Link::before_hello(wss::Bytes bytes) noexcept {
    wire::Event event;
    const auto *error = codec_.decode(Sender::server, {}, bytes, event) == wire::Status::accept
                            ? std::get_if<wire::Error>(&event.body)
                            : nullptr;
    return error && error->fatal ? terminal(event) : refuse(1002);
}

wss::Decision Link::negotiate(bool binary, wss::Bytes bytes) noexcept {
    wire::Event event;
    const auto status =
        binary ? wire::Status::invalid_control : codec_.decode(Sender::server, {}, bytes, event);
    if (status != wire::Status::accept) {
        const auto code = static_cast<std::uint32_t>(wire::close_code(status));
        return refuse(code ? code : 1002, status == wire::Status::unsupported_profile);
    }
    if (wire::terminal(event)) {
        return terminal(event);
    }
    const auto *ack = std::get_if<wire::Ack>(&event.body);
    return ack ? confirm(event, *ack) : refuse(1002);
}

wss::Decision Link::confirm(const wire::Event &event, const wire::Ack &ack) noexcept {
    if (wire::confirm(offer_, event.sid, ack) != wire::Status::accept || !streams_.reset(ack)) {
        return refuse(1002, true);
    }
    if (!media_.configure(ack)) {
        return {wss::Action::retry, 1000}; // The last sound is still leaving the device.
    }
    sid_ = event.sid;
    caps_ = {};
    for (std::size_t i = 0; i < offer_.caps.size; ++i) {
        if (ack.caps.contains(offer_.caps.items[i])) {
            caps_.items[caps_.size++] = offer_.caps.items[i];
        }
    }
    ++counts_.sessions;
    const bool resumed = ack.resume_state == "context";
    counts_.resumed += resumed ? 1U : 0U;
    blocked_ = abort_ = false;
    close_.reset();
    outbox_.clear();
    const auto cap = static_cast<std::uint16_t>(ack.max_payload);
    note("online", 0, 0, resumed ? 1 : 0);
    step(session::Connected{client_.generation(), sid_, ack.up});
    MIKROBI_ENSURE(online());
    return {wss::Action::confirmed, 0, 0, cap};
}

// Received messages. Local effects are immediate, writes wait for flush.

wss::Decision Link::message(bool binary, wss::Bytes bytes) noexcept {
    if (!online()) {
        // After a local close without a code the rest of the batch has no session any more.
        return client_.state() == wss::State::ready ? wss::Decision{} : negotiate(binary, bytes);
    }
    const auto at = line_.heard_us();
    decision_ = {};
    if (binary) {
        packet(bytes, at);
    } else {
        control(bytes, at);
    }
    if (close_ && *close_) {
        decision_ = refuse(*close_);
    }
    close_.reset();
    return decision_;
}

void Link::control(wss::Bytes bytes, std::uint64_t at) noexcept {
    wire::Event event;
    const auto generation = turn_.state().generation;
    const auto status = codec_.decode(Sender::server, {"sim", sid_, &caps_}, bytes, event);
    if (status != wire::Status::accept) {
        step(session::Rejected{{generation}, status, at}, at);
        if (const auto code = std::exchange(close_, std::nullopt); code && *code) {
            decision_ = refuse(*code, status == wire::Status::unsupported_profile);
        }
        return;
    }
    if (std::holds_alternative<wire::MediaEnd>(event.body) && event.turn == turn_.state().turn) {
        media_end(event, at);
        return;
    }
    const auto result = step(session::Peer{generation, event, at}, at, &event);
    if (wire::terminal(event)) {
        decision_ = terminal(event);
    } else if (const auto *error = std::get_if<wire::Error>(&event.body)) {
        ++counts_.recoverable;
        note("error", event.turn, event.stream, error->retry_ms.value_or(0));
    } else if (result != Result::accept || !online()) {
        return;
    } else if (std::holds_alternative<wire::Cancel>(event.body)) {
        ++counts_.peer_cancels;
        decision_.fence_turn = event.turn;
        line_.withdraw(event.turn, false);
        note("peer_cancel", event.turn);
    } else if (std::holds_alternative<wire::Cancelled>(event.body)) {
        ++counts_.settled_cancels;
        decision_.acknowledged_turn = event.turn;
        note("cancel_settled", event.turn);
    } else if (std::holds_alternative<wire::ListenClose>(event.body)) {
        decision_.closed_upload_turn = event.turn;
        line_.withdraw(event.turn, true);
    }
}

void Link::media_end(const wire::Event &event, std::uint64_t at) noexcept {
    const auto generation = turn_.state().generation;
    const auto status =
        streams_.end(event.turn, event.stream, std::get<wire::MediaEnd>(event.body));
    if (status == wire::Status::accept) {
        step(session::Peer{generation, event, at}, at, &event);
    } else {
        step(session::Rejected{{generation, event.turn, event.stream}, status, at}, at);
    }
}

void Link::packet(wss::Bytes bytes, std::uint64_t at) noexcept {
    const auto generation = turn_.state().generation;
    wire::Header header;
    auto status = wire::read_header(bytes, header);
    if (status == wire::Status::accept) {
        status = streams_.lookup(Sender::server, header.stream);
        status = status == wire::Status::invalid_control ? wire::Status::invalid_media : status;
    }
    if (status != wire::Status::accept) {
        step(session::Rejected{{generation, 0, header.stream}, status, at}, at);
        return;
    }
    receive_ = false;
    step(session::Packet{generation, header, at}, at);
    if (!receive_) {
        return;
    }
    const auto tag = turn_.tag();
    wire::Frame frame;
    status = streams_.packet(Sender::server, bytes, frame);
    if (status != wire::Status::accept) {
        step(session::Rejected{tag, status, at}, at);
        return;
    }
    ++counts_.packets_down;
    const auto taken = media_.packet(header, bytes.substr(wire::header_bytes));
    if (taken != hal::Status::ok) {
        abort_turn(taken == hal::Status::busy ? session::Cause::backpressure
                                              : session::Cause::media_gap,
                   at);
    }
}

void Link::turn_open(wss::Time, std::uint32_t turn, wss::OpenResult result) noexcept {
    if (result == wss::OpenResult::withdrawn) {
        // Turn has consumed the ID, but the peer never saw it. Only a new session agrees again.
        ++counts_.withdrawn_opens;
        note("open_withdrawn", turn);
        lose(detected_us_);
    }
}
void Link::stream_open(wss::Time socket, std::uint32_t turn, std::uint32_t,
                       wss::OpenResult result) noexcept {
    turn_open(socket, turn, result);
}

void Link::written(wss::Time, wss::Kind kind, std::uint32_t, wss::Time completed) noexcept {
    // The hook has no stream and no token, so the tag is that of the action.
    const bool ours = kind == wss::Kind::cancel;
    step(session::Written{ours ? cancel_tag_ : cancelled_tag_,
                          ours ? Effect::cancel : Effect::cancelled, completed},
         completed);
}

session::Count Link::mute(session::Tag output, session::Count reported) noexcept {
    const auto muted = media_.mute(reported, std::min(detected_us_, now()));
    if (!muted.in_time) {
        lose(detected_us_);
    }
    note("mute", output.turn, output.stream, muted.played);
    return muted.played;
}

Link::Pace Link::pace_of(Phase phase) noexcept {
    switch (phase) {
    case Phase::idle:
    case Phase::capture: // Limited by its samples.
    case Phase::waiting: // Limited by Turn.
        return Pace::none;
    case Phase::playing:
    case Phase::draining:
        return Pace::sound;
    default:
        return Pace::silence;
    }
}

// Transport.

void Link::lose(std::uint64_t detected_us) noexcept {
    if (!abort_) {
        abort_ = true;
        abort_us_ = detected_us;
    }
}

void Link::settle_abort() noexcept {
    if (line_.broken()) {
        lose(now());
    }
    if (!abort_) {
        return;
    }
    ++counts_.aborts;
    client_.abort(client_.generation(), abort_us_);
    if (online()) {
        step(session::Disconnected{turn_.state().generation});
    }
    abort_ = false;
    close_.reset();
}

void Link::watch_transport() noexcept {
    if (online() && (client_.state() != wss::State::ready ||
                     client_.generation() != turn_.state().generation)) {
        step(session::Disconnected{turn_.state().generation});
    }
    if (stopping_us_ &&
        (client_.state() == wss::State::waiting || now() - *stopping_us_ >= goodbye_us)) {
        client_.stop();
    }
}

bool Link::writable() const noexcept {
    return online() && !abort_ && client_.state() == wss::State::ready && outbox_.empty() &&
           line_.controls() < control_slots;
}

void Link::poll() noexcept {
    queued_ = false;
    client_.poll();
    watch_transport();
    step(session::Tick{});
    offer_wanted();
    flush();
    settle_abort();
    playback();
    open_capture();
    capture();
    watch_progress();
    flush();
    settle_abort();
}

std::uint64_t Link::next_due() const noexcept {
    const auto turn = turn_.next_deadline().value_or(UINT64_MAX);
    return queued_ ? now() : std::min(turn, client_.next_due());
}

void Link::stop() noexcept {
    if (stopping_us_) {
        return;
    }
    stopping_us_ = now();
    if (online()) {
        abort_turn(session::Cause::shutdown, now());
        send(wss::Kind::goodbye, {sid_, 0, 0, wire::Goodbye{"shutdown"}});
        flush();
        settle_abort();
    } else {
        client_.stop();
    }
}

bool Link::closed() const noexcept {
    return stopping_us_ && (client_.state() == wss::State::off || denied());
}

void Link::drop() noexcept {
    lose(now());
    settle_abort();
}

// Media.

void Link::playback() noexcept {
    const auto status = media_.poll();
    if (!outputs(turn_.state().phase)) {
        return;
    }
    if (status != hal::Status::ok) {
        abort_turn(status == hal::Status::timed_out ? session::Cause::timeout
                                                    : session::Cause::media_gap,
                   now());
        return;
    }
    if (turn_.state().phase == Phase::buffering && media_.sounding()) {
        step(session::Play{turn_.tag()});
    }
    if (writable()) {
        if (const auto report = media_.report()) {
            step(session::Report{turn_.tag(), *report});
        }
    }
}

void Link::open_capture() noexcept {
    const auto phase = turn_.state().phase;
    if ((phase != Phase::queued && phase != Phase::reserved) || !writable()) {
        return;
    }
    if (!opening_) {
        opening_ = media_.open();
    }
    if (opening_) {
        // The history only opens behind the acoustic tail, so a retried commit stays clean.
        step(session::Commit{turn_.tag(), true, config_.manual, *opening_});
    }
}

void Link::capture() noexcept {
    while (turn_.state().phase == Phase::capture && writable() && line_.media() < media_slots) {
        if (!limit_ && media_.uploaded().samples >= capture_limit) {
            limit_ = true;
            media_.finish();
        }
        const auto status = media_.encode(packet_);
        if (status == audio::CaptureStatus::ok) {
            step(session::Upload{turn_.tag()});
        } else if (status != audio::CaptureStatus::wait) {
            abort_turn(session::Cause::backpressure, now());
        } else {
            if (media_.finished()) {
                const auto sent = media_.uploaded();
                step(session::Stop{turn_.tag(), sent.packets, sent.samples, limit_});
            }
            return;
        }
    }
}

// The server owns the reply deadline. This only ends a turn that nobody else will. The wait for
// audio is one period, however many phases it passes through.
void Link::watch_progress() noexcept {
    const auto pace = pace_of(turn_.state().phase);
    if (pace != pace_) {
        pace_ = pace;
        pace_us_ = now();
    }
    if (pace != Pace::none &&
        now() - pace_us_ >= (pace == Pace::sound ? stream_limit_us : reply_limit_us)) {
        abort_turn(session::Cause::timeout, now());
    }
}

// Intents.

// Turn takes a start only while idle, and a wake only with a free writer. During the short wait for
// the settlement of a cancel the wish is kept with the tag of its observation and offered again,
// with a fresh tail check.
bool Link::offer(const Wish &wish) noexcept {
    const auto phase = turn_.state().phase;
    if (!online() || stopping_us_ || (phase != Phase::idle && phase != Phase::waiting)) {
        return false; // No voice barge-in: a wake during a turn has no effect.
    }
    wanted_ = wish;
    offer_wanted();
    flush();
    settle_abort();
    return true;
}

void Link::offer_wanted() noexcept {
    if (!wanted_ || turn_.state().phase != Phase::idle || !writable()) {
        return;
    }
    const auto wish = *std::exchange(wanted_, std::nullopt);
    media_.arm(false);
    resuming_ = false;
    const auto result = std::visit([this](const auto &input) { return step(input); }, wish);
    if (result == Result::retry) {
        wanted_ = wish;
    }
}

void Link::talk() noexcept {
    switch (turn_.state().phase) {
    case Phase::capture:
        finish();
        break;
    case Phase::queued:
        if (resuming_) { // The user wants to speak now anyway. The next press takes it back.
            resuming_ = false;
            note("talk");
            step(session::Start{turn_.tag()});
            break;
        }
        cancel();
        break;
    case Phase::idle:
    case Phase::waiting:
        if (!wanted_) {
            note("talk");
            offer(session::Start{turn_.tag()});
            break;
        }
        [[fallthrough]]; // The second press takes the first one back.
    default:
        cancel();
        break;
    }
}

void Link::finish() noexcept {
    if (turn_.state().phase == Phase::capture) {
        note("finish", turn_.state().turn);
        media_.finish();
    }
}

void Link::cancel() noexcept {
    wanted_.reset();
    abort_turn(session::Cause::button, now());
    flush();
    settle_abort();
}

bool Link::wake(session::Detector source, bool greeting) noexcept {
    return offer(session::Wake{turn_.tag(), source, greeting});
}

} // namespace mikrobi::app
