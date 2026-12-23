#include "mikrobi/app/link.hpp"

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
constexpr unsigned media_slots = 3;
// A flood refills the pool after every packet that is played, 60 ms at most. A pool that kept
// room for longer than this was relieved. A late poll shows no more than a timely one.
constexpr std::uint64_t relief_us = 100'000;
constexpr std::uint64_t poll_us = 10'000;
constexpr std::uint64_t saturated_us = second_us;

bool outputs(Phase phase) noexcept {
    return phase == Phase::buffering || phase == Phase::playing || phase == Phase::draining;
}
} // namespace

Link::Link(const Ports &ports, Config config, Random random)
    : clock_(ports.clock), voice_(ports.voice), observer_(ports.observer), marker_(ports.recorder),
      config_(std::move(config)), random_(std::move(random)), line_(ports.network, ports.tx.data),
      client_(line_, ports.clock, *this, config_.endpoint, ports.tx, ports.rx) {}

bool Link::random(std::uint8_t *out, std::size_t length) noexcept { return random_(out, length); }

void Link::note(const char *name, std::uint32_t turn, std::uint32_t stream,
                std::int64_t value) noexcept {
    observer_.note({now(), name, turn, stream, value});
}

// Negotiation.

wss::Bytes Link::hello() noexcept {
    offer_ = {};
    offer_.board = config_.board;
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
    [[maybe_unused]] const auto status =
        codec_.encode(Sender::device, {config_.board, {}}, {{}, 0, 0, offer_}, text_.data(),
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
    const auto expected = online() ? context() : wire::Context{};
    const auto *error =
        codec_.decode(Sender::server, expected, bytes, event) == wire::Status::accept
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
    if (!voice_.configure({ack.up, ack.down, ack.max_payload})) {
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
    // The read is older than now if a held packet was ahead. Turn needs its time as evidence. The
    // budget of a peer cancel starts with it. That of a fault starts now, when we detect it.
    const auto at = client_.received_at();
    decision_ = {};
    if (binary) {
        if (waits(bytes)) {
            return {wss::Action::hold};
        }
        packet(bytes, at);
    } else {
        control(bytes, at);
    }
    if (close_ && *close_) {
        decision_ = refuse(*close_);
    }
    if (decision_.close_code != 0) {
        counts_.last_close = decision_.close_code;
    }
    close_.reset();
    return decision_;
}

bool Link::overtakes(wss::Bytes text) noexcept {
    wire::Event event;
    return codec_.decode(Sender::server, context(), text, event) == wire::Status::accept &&
           std::holds_alternative<wire::Cancel>(event.body) && event.turn == turn_.state().turn;
}

void Link::control(wss::Bytes bytes, std::uint64_t at) noexcept {
    wire::Event event;
    const auto generation = turn_.state().generation;
    const auto status = codec_.decode(Sender::server, context(), bytes, event);
    if (status != wire::Status::accept) {
        reject({generation}, status, at);
        if (const auto code = std::exchange(close_, std::nullopt); code && *code) {
            decision_ = refuse(*code, status == wire::Status::unsupported_profile);
        }
        return;
    }
    if (std::holds_alternative<wire::MediaEnd>(event.body) && event.turn == turn_.state().turn) {
        media_end(event, at);
        return;
    }
    const bool peer_cancel = std::holds_alternative<wire::Cancel>(event.body);
    const auto result =
        step(session::Peer{generation, event, at}, peer_cancel ? at : now(), &event);
    if (wire::terminal(event)) {
        decision_ = terminal(event);
    } else if (const auto *error = std::get_if<wire::Error>(&event.body)) {
        ++counts_.recoverable;
        note("error", event.turn, event.stream, error->retry_ms.value_or(0));
    } else if (result != Result::accept || !online()) {
        return;
    } else if (peer_cancel) {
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

void Link::reject(session::Tag tag, wire::Status status, std::uint64_t at) noexcept {
    const auto time = status == wire::Status::discard ? at : now();
    step(session::Rejected{tag, status, time}, time);
}

void Link::media_end(const wire::Event &event, std::uint64_t at) noexcept {
    const auto generation = turn_.state().generation;
    const auto status =
        streams_.end(event.turn, event.stream, std::get<wire::MediaEnd>(event.body));
    if (status == wire::Status::accept) {
        step(session::Peer{generation, event, at}, now(), &event);
    } else {
        reject({generation, event.turn, event.stream}, status, at);
    }
}

// After a stall the late packets arrive at once, more than the pool may hold. They stay in the
// socket, in order, until playback makes room. Only the valid next packet may wait. A paced server
// lets the pool run down again. One that keeps it full is not pacing.
bool Link::waits(wss::Bytes bytes) noexcept {
    wire::Header header;
    if (!outputs(turn_.state().phase) || !voice_.full() ||
        streams_.check_packet(Sender::server, bytes, header) != wire::Status::accept) {
        return false;
    }
    if (!full_since_us_) {
        full_since_us_ = now();
        note("full", turn_.tag().turn, header.stream);
    }
    if (now() - *full_since_us_ < saturated_us) {
        return true;
    }
    abort_turn(session::Cause::backpressure, now());
    return false;
}

// After the client's poll, so what the server had ready is in the pool.
void Link::relieve() noexcept {
    const auto passed = std::min(now() - polled_us_, poll_us);
    polled_us_ = now();
    room_us_ = voice_.full() ? 0 : room_us_ + passed;
    if (room_us_ > relief_us) {
        full_since_us_.reset();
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
        reject({generation, 0, header.stream}, status, at);
        return;
    }
    receive_ = false;
    step(session::Packet{generation, header, at}, now());
    if (!receive_) {
        return;
    }
    const auto tag = turn_.tag();
    wire::Frame frame;
    status = streams_.packet(Sender::server, bytes, frame);
    if (status != wire::Status::accept) {
        reject(tag, status, at);
        return;
    }
    ++counts_.packets_down;
    const auto taken = voice_.packet(header, bytes.substr(wire::header_bytes));
    if (taken != hal::Status::ok) {
        abort_turn(taken == hal::Status::busy ? session::Cause::backpressure
                                              : session::Cause::media_gap,
                   now());
        return;
    }
    mark(diag::Event::first_downlink_accepted);
}

void Link::turn_open(wss::Time, std::uint32_t turn, wss::OpenResult result) noexcept {
    if (result == wss::OpenResult::withdrawn && !abort_) { // Once, also for a wake and its upload.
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
    const auto muted = voice_.mute(reported, std::min(detected_us_, now()));
    if (!muted.in_time) {
        lose(detected_us_);
    }
    mark(diag::Event::abort_output_dropped);
    note("mute", output.turn, output.stream, muted.played);
    return muted.played;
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
    if (line_.packets_sent() != packets_sent_) {
        mark(diag::Event::first_uplink_write);
    }
    relieve();
    watch_transport();
    step(session::Tick{});
    offer_wanted();
    flush();
    settle_abort();
    playback();
    open_capture();
    capture();
    if (limits_.expired(turn_.state(), now())) {
        abort_turn(session::Cause::timeout, now());
    }
    flush();
    settle_abort();
}

std::uint64_t Link::next_due() const noexcept {
    const auto turn = std::min(turn_.next_deadline().value_or(UINT64_MAX),
                               limits_.next_deadline().value_or(UINT64_MAX));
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

void Link::follow(std::uint32_t way) noexcept {
    if (way == way_ || stopping_us_) {
        return;
    }
    if (way_ != 0) {
        drop();
        client_.stop();
    }
    way_ = way;
    if (way_ != 0) {
        client_.start();
    }
}

bool Link::drop() noexcept {
    const bool acts = online();
    lose(now());
    settle_abort();
    return acts;
}

// Media.

void Link::playback() noexcept {
    const auto status = voice_.poll();
    if (!outputs(turn_.state().phase)) {
        return;
    }
    if (status != hal::Status::ok) {
        abort_turn(status == hal::Status::timed_out ? session::Cause::timeout
                                                    : session::Cause::media_gap,
                   now());
        return;
    }
    if (voice_.sounding() && sounded_ != turn_.tag().stream) {
        // A short reply can be complete, and so draining, before its first block sounds.
        sounded_ = turn_.tag().stream;
        ++counts_.sounded;
        note("play", turn_.tag().turn, sounded_);
        if (turn_.state().phase == Phase::buffering) {
            step(session::Play{turn_.tag()});
        }
    }
    if (writable()) {
        if (const auto report = voice_.report()) {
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
        opening_ = voice_.open();
    }
    if (!opening_ && voice_.deaf()) {
        if (phase == Phase::queued) { // The turn owner reports only the loss in an open turn.
            ++counts_.speech_lost;
            note("speech_lost");
        }
        abort_turn(session::Cause::backpressure, now());
        return;
    }
    if (opening_) {
        // The history only opens behind the acoustic tail, so a retried commit stays clean.
        step(session::Commit{turn_.tag(), true, config_.manual, *opening_});
    }
}

void Link::capture() noexcept {
    while (turn_.state().phase == Phase::capture && writable() && line_.media() < media_slots) {
        if (!limit_ && voice_.uploaded().samples >= session::Limits::capture_samples) {
            limit_ = true;
            marker_.endpoint(clock_.now());
            voice_.finish();
        }
        const auto status = voice_.encode(packet_);
        if (status == audio::CaptureStatus::ok) {
            step(session::Upload{turn_.tag()});
        } else if (status != audio::CaptureStatus::wait) {
            abort_turn(session::Cause::backpressure, now());
        } else {
            if (voice_.finished()) {
                const auto sent = voice_.uploaded();
                step(session::Stop{turn_.tag(), sent.packets, sent.samples, limit_});
            }
            return;
        }
    }
}

// Intents.

void Link::begin_marks(diag::Origin origin) noexcept {
    voice_.follow(marker_.begin(origin, clock_.now()));
}

// Turn takes a start only while idle, and a wake only with a free writer. During the short wait for
// the settlement of a cancel the wish is kept with the tag of its observation and offered again.
// Its mark stays at the press, so what was said while it waited is uploaded too.
bool Link::offer(const Wish &wish) noexcept {
    const auto phase = turn_.state().phase;
    if (!online() || stopping_us_ || (phase != Phase::idle && phase != Phase::waiting)) {
        return false; // No voice barge-in: a wake during a turn has no effect.
    }
    begin_marks(std::holds_alternative<session::Wake>(wish.opener) ? diag::Origin::wake
                                                                   : diag::Origin::button);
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
    voice_.arm(wish.mark);
    resuming_ = false;
    detected_ = wish.detected;
    const auto result = std::visit([this](const auto &input) { return step(input); }, wish.opener);
    if (result == Result::retry) {
        wanted_ = wish;
    }
}

bool Link::talk() noexcept {
    if (!online() || stopping_us_) {
        return false;
    }
    switch (turn_.state().phase) {
    case Phase::capture:
        return finish();
    case Phase::queued:
        if (resuming_) { // The user wants to speak now anyway. The next press takes it back.
            resuming_ = false;
            note("talk");
            step(session::Start{turn_.tag()});
            break;
        }
        return cancel();
    case Phase::idle:
    case Phase::waiting:
        if (!wanted_) {
            note("talk");
            return offer({session::Start{turn_.tag()}, voice_.heard()});
        }
        [[fallthrough]]; // The second press takes the first one back.
    default:
        return cancel();
    }
    return true;
}

bool Link::finish() noexcept {
    if (turn_.state().phase != Phase::capture) {
        return false;
    }
    note("finish", turn_.state().turn);
    marker_.endpoint(clock_.now()); // Everything after this moment is cut off.
    voice_.finish();
    return true;
}

bool Link::cancel() noexcept { return give_up(session::Cause::button); }

void Link::fail() noexcept { give_up(session::Cause::media_gap); }

bool Link::give_up(session::Cause cause) noexcept {
    const auto phase = turn_.state().phase;
    const bool acts = wanted_ || (phase != Phase::idle && phase != Phase::waiting);
    if (wanted_) {
        marker_.finish(diag::Outcome::cancelled); // It has no turn yet that could end.
    }
    wanted_.reset();
    abort_turn(cause, now());
    flush();
    settle_abort();
    return acts;
}

bool Link::wake(session::Detector source, bool greeting) noexcept {
    return offer({session::Wake{turn_.tag(), source, greeting}, voice_.heard()});
}

bool Link::detected(session::Detector source, std::uint64_t mark) noexcept {
    return offer({session::Wake{turn_.tag(), source, false}, mark, true});
}

} // namespace mikrobi::app
