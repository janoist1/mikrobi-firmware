#include "mikrobi/wss/client.hpp"
#include "mikrobi/contract/contract.hpp"

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace mikrobi::wss {
using hal::Status;
namespace {
using detail::abort_budget;
using detail::plus;
using detail::write_budget;
// FEN-7 is a limit on our own action, so its timer fires early. After a late
// wake and a ready-queue pass, the HAL pass that returns all loans must still fit.
constexpr Time wake_lag = 20'000, ready_pass = 10'000, teardown = 10'000;
constexpr Time abort_margin = wake_lag + ready_pass + teardown;
constexpr Time abort_trigger(Time end) { return end == UINT64_MAX ? end : end - abort_margin; }
// A fence can outlast its limit. Keep pumping it without spinning.
constexpr Time drain_poll = 10'000;
// A session this long clears an old outage. A peer that accepts and drops us
// sooner still meets a growing backoff.
constexpr Time backoff_start = 1'000'000, backoff_limit = 30'000'000, stable_session = 5'000'000;
bool live(State state) {
    return state == State::connecting || state == State::upgrading || state == State::hello ||
           state == State::ready || state == State::closing;
}
bool urgent(Kind kind) { return kind == Kind::cancel || kind == Kind::cancelled; }
bool upload(Kind kind, std::uint32_t stream) {
    return kind == Kind::media || kind == Kind::upload || stream != 0;
}
} // namespace

Client::Client(hal::Network &net, const hal::MonotonicClock &clock, Session &session,
               const hal::TlsEndpoint &endpoint, Slot tx, Slot rx) noexcept
    : net_(net), clock_(clock), session_(session), endpoint_(endpoint), tx_(tx), rx_(rx) {
    MIKROBI_REQUIRE(tx.data && rx.data && !(tx.buffer.handle == rx.buffer.handle));
    MIKROBI_REQUIRE(tx.buffer.bytes >= send_capacity && rx.buffer.bytes);
}
Client::~Client() { MIKROBI_REQUIRE(!live(state_) && state_ != State::draining); }

template <class T>
hal::Receiver<T> Client::Pending<T>::arm(hal::Operation operation, Client &client) noexcept {
    owner = &client;
    MIKROBI_REQUIRE(!busy && !done);
    id = operation;
    busy = true;
    return {this, [](void *context, const T &event) noexcept {
                auto &pending = *static_cast<Pending *>(context);
                const hal::Completion &result = [](const T &record) -> const hal::Completion & {
                    if constexpr (std::is_same_v<T, hal::Completion>) {
                        return record;
                    } else {
                        return record.result;
                    }
                }(event);
                if (pending.busy && result.operation == pending.id) {
                    pending.observed = pending.owner->clock_.now().us;
                    pending.delivery = ++pending.owner->deliveries_;
                    pending.value = event;
                    pending.busy = false;
                    pending.done = true;
                }
            }};
}

hal::Request Client::request(Time deadline) noexcept {
    MIKROBI_REQUIRE(sequence_ < UINT64_MAX);
    return {{{generation_}, ++sequence_}, {{deadline}}};
}

void Client::start() noexcept {
    wanted_ = true;
    if (state_ == State::off) {
        state_ = State::waiting;
    }
}
void Client::stop() noexcept {
    wanted_ = false;
    // Drops a server delay. Our own backoff still binds the next start.
    retry_ = std::min(retry_, backoff_);
    if (live(state_)) {
        retire(State::off, clock_.now().us);
    } else if (state_ == State::draining) {
        next_ = State::off;
    } else {
        state_ = State::off;
    }
}
void Client::abort(Time socket_id, Time detected) noexcept {
    if (socket_id == generation_ && live(state_)) {
        detected = std::min(detected, clock_.now().us);
        retire(state_ == State::closing ? next_ : State::waiting, detected, delay_);
    }
}
void Client::power(bool hold) noexcept {
    if (power_held_ != hold) {
        power_held_ = hold;
        session_.handshake_power(hold);
    }
}

void Client::connect() noexcept {
    MIKROBI_REQUIRE(state_ == State::waiting && generation_ <= UINT64_MAX - 3);
    generation_ = generation_ ? generation_ + 2 : 1;
    sequence_ = 0;
    state_ = State::connecting;
    deliveries_ = 0;
    ending_ = reply_ = committed_ = ping_writing_ = hello_written_ = refused_ = false;
    pending_close_.reset();
    pending_open_ = 0;
    ack_due_ = awaiting_turn_ = 0;
    pong_due_ = reply_due_ = delay_ = fenced_turn_ = order_ = response_size_ = 0;
    closed_upload_turn_ = 0;
    packet_cap_ = packet_limit;
    decoder_.reset();
    power(true);
    phase_due_ = plus(clock_.now().us, 10'000'000);
    auto r = request(phase_due_);
    auto status = net_.connect(r, endpoint_, connection_.arm(r.operation, *this));
    if (status != Status::ok) {
        connection_ = {};
        fail(status);
    }
}

void Client::fail(Status status) noexcept {
    refused_ = refused_ || (state_ == State::connecting && status == Status::verification_failed);
    if (held_) {
        verdict();
        if (!live(state_)) {
            return;
        }
    }
    // Past ready the peer and the profile have proven themselves.
    const bool denied = !ready_at_ && (status == Status::verification_failed ||
                                       status == Status::unsupported || status == Status::invalid);
    retire(state_ == State::closing ? next_
           : denied                 ? State::denied
                                    : State::waiting,
           clock_.now().us, delay_);
}

void Client::retire(State next, Time detected, Time delay) noexcept {
    MIKROBI_REQUIRE(live(state_));
    abort_due_ = std::min(abort_limit(), plus(detected, abort_budget));
    state_ = State::draining;
    next_ = next;
    queue_ = {};
    held_.reset();
    const hal::Generation through{generation_};
    net_.cancel(through);
    const auto now = clock_.now().us;
    hal::Request r{{{generation_ + 1}, 1}, {{abort_due_}}};
    if (now >= abort_due_ || net_.abort(r, through, fence_.arm(r.operation, *this)) != Status::ok) {
        fence_ = {};
        ++counts_.abort_failures;
    }
    power(false);
    repoll_ = now;
    if (ready_at_ && now - *ready_at_ >= stable_session) {
        window_ = backoff_start;
    }
    ready_at_.reset();
    delay = std::min(delay, delay_limit);
    if (next == State::waiting && ending_) {
        next_ = State::off; // Our goodbye is a clean end, however it was cut short.
    } else if (next == State::waiting) {
        std::uint32_t random{};
        if (!session_.random(reinterpret_cast<std::uint8_t *>(&random), sizeof(random))) {
            next_ = State::denied;
        } else {
            const Time jitter = window_ / 2 + random % (window_ / 2 + 1);
            backoff_ = plus(now, jitter);
            delay = std::max(delay, jitter);
            window_ = std::min(backoff_limit, window_ * 2);
        }
    }
    if (delay) {
        retry_ = plus(now, delay);
    }
    MIKROBI_ENSURE(!power_held_ && state_ == State::draining);
}

void Client::clear_tx() noexcept {
    MIKROBI_REQUIRE(!writing_.busy);
    std::fill_n(tx_.data, send_capacity, 0);
    unsent_ = 0;
    sending_ = Kind::control;
    sending_turn_ = sending_stream_ = 0;
}
void Client::drain() noexcept {
    if (connection_.busy || writing_.busy || reading_.busy || fence_.busy) {
        return;
    }
    if (fence_.done && fence_.value.status != Status::ok) {
        ++counts_.abort_failures;
    }
    connection_ = {};
    reading_ = {};
    writing_ = {};
    fence_ = {};
    clear_tx();
    // Only a denial outranks the owner's latest start, stop or goodbye.
    state_ = next_ == State::denied ? next_ : wanted_ ? State::waiting : State::off;
    MIKROBI_ENSURE(!live(state_));
}

Time Client::abort_limit() const noexcept {
    Time end = reply_due_ ? reply_due_ : UINT64_MAX;
    if (unsent_ && urgent(sending_)) {
        end = std::min(end, write_due_);
    }
    for (const auto &item : queue_) {
        if (item.due) {
            end = std::min(end, item.due);
        }
    }
    return end;
}

Time Client::timeout() const noexcept {
    Time due = abort_trigger(abort_limit());
    if (state_ != State::ready && state_ != State::closing) {
        due = std::min(due, phase_due_);
    }
    if (unsent_ && !staged()) {
        due = std::min(due, write_due_);
    }
    if (pong_due_) {
        due = std::min(due, pong_due_);
    }
    if (ack_due_) {
        due = std::min(due, ack_due_);
    }
    return due;
}

bool Client::staged() const noexcept {
    return unsent_ && sending_turn_ && !urgent(sending_) && !committed_ && !writing_.busy;
}

bool Client::taken() const noexcept {
    return committed_ || (writing_.done && writing_.value.result.status == Status::ok);
}

Time Client::next_due() const noexcept {
    if (state_ == State::waiting) {
        return retry_;
    }
    if (state_ == State::draining) {
        return std::max(abort_trigger(abort_due_), repoll_);
    }
    if (!live(state_)) {
        return UINT64_MAX;
    }
    if (staged()) {
        return clock_.now().us;
    }
    const auto due = timeout();
    if (state_ == State::ready && !pong_due_ && !unsent_) {
        return std::min(due, plus(idle_, 20'000'000));
    }
    return due;
}

void Client::check_time() noexcept {
    const auto now = clock_.now().us;
    if (state_ == State::hello && now >= phase_due_) {
        close(1002, State::waiting);
    } else if (live(state_) && now >= timeout()) {
        retire(state_ == State::closing ? next_ : State::waiting, now, delay_);
    }
}

void Client::poll() noexcept {
    check_time();
    // Keep an unstarted turn frame withdrawable until the poll that can
    // actually move bytes. A HAL loan alone gives no proof of commitment.
    if (state_ == State::ready && staged()) {
        write_due_ = plus(clock_.now().us, write_budget);
        send();
    }
    // The port can deliver a result before the trigger and return after it.
    // Consume those outcomes before sampling the timers again.
    net_.poll();
    if (state_ == State::draining) {
        drain();
        // Pace only a late fence. Never move the wakeup past the trigger.
        const auto now = clock_.now().us;
        repoll_ = now >= abort_trigger(abort_due_) ? plus(now, drain_poll) : 0;
    }
    if (state_ == State::waiting && clock_.now().us >= retry_) {
        connect();
        return;
    }
    if (!live(state_)) {
        return;
    }
    completions();
    check_time();
    if (!live(state_) || state_ == State::connecting) {
        return;
    }
    if (!unsent_ && (state_ == State::ready || state_ == State::hello)) {
        write_next();
    }
    if (unsent_ && !writing_.busy && !staged() && live(state_)) {
        send();
    }
    if (!reading_.busy && !held_ &&
        (state_ == State::ready || state_ == State::hello ||
         (state_ == State::upgrading && !unsent_))) {
        receive();
    }
    MIKROBI_INVARIANT(!writing_.busy || unsent_);
}

void Client::completions() noexcept {
    if (connection_.done) {
        connection_.done = false;
        connected();
    }
    // An answer counts only after the callback for the last byte of its
    // request, so handle both directions in the order the HAL delivered them.
    const bool read_first = reading_.delivery < writing_.delivery;
    if (read_first) {
        input();
    }
    if (writing_.done && writing_.value.result.status == Status::ok && live(state_)) {
        writing_.done = false;
        sent();
    }
    if (!read_first) {
        input();
    }
    // A peer may send a final policy close and disconnect in the same
    // poll. Preserve that verdict even when our concurrent write failed.
    if (writing_.done && live(state_)) {
        fail(writing_.value.result.status);
    }
}

void Client::receive() noexcept {
    auto r = request(state_ == State::ready ? UINT64_MAX : phase_due_);
    auto buffer = rx_.buffer;
    buffer.bytes = std::min<std::uint32_t>(buffer.bytes, text_limit);
    auto status = net_.receive(r, buffer, reading_.arm(r.operation, *this));
    if (status != Status::ok) {
        reading_ = {};
        fail(status);
    }
}

void Client::send() noexcept {
    auto r = request(std::min(write_due_, abort_trigger(abort_limit())));
    auto status = net_.send(r, {tx_.buffer.handle, static_cast<std::uint32_t>(unsent_)},
                            writing_.arm(r.operation, *this));
    if (status != Status::ok) {
        writing_ = {};
        fail(status);
    }
}

void Client::sent() noexcept {
    const auto &event = writing_.value;
    if (event.result.status != Status::ok || !(event.buffer == tx_.buffer.handle) || !event.bytes ||
        event.bytes > unsent_) {
        fail(event.result.status);
        return;
    }
    idle_ = writing_.observed;
    if (sending_ == Kind::turn_open && !committed_) {
        MIKROBI_INVARIANT(pending_open_ == sending_turn_);
        pending_open_ = 0;
        session_.turn_open(generation_, sending_turn_, OpenResult::committed);
    }
    if (sending_stream_) {
        session_.stream_open(generation_, sending_turn_, sending_stream_, OpenResult::committed);
        sending_stream_ = 0;
    }
    unsent_ -= event.bytes;
    if (unsent_) {
        committed_ = true;
        std::memmove(tx_.data, tx_.data + event.bytes, unsent_);
        return;
    }
    committed_ = false;
    frame_sent();
    sending_ = Kind::control;
    sending_turn_ = 0;
}

void Client::frame_sent() noexcept {
    if (state_ == State::upgrading) {
        clear_tx();
    } else if (state_ == State::hello) {
        hello_written_ = true;
    } else if (state_ == State::closing) {
        if (pending_close_) {
            write_close(*pending_close_);
        } else {
            retire(next_, idle_, delay_);
        }
    } else if (ping_writing_) {
        ping_writing_ = false;
        pong_due_ = plus(idle_, 10'000'000);
    } else if (urgent(sending_)) {
        if (sending_ == Kind::cancel && held_) {
            // It was read before this write, so it cannot answer it.
            yielding_ = true;
            input();
            yielding_ = false;
            if (state_ != State::ready) {
                return;
            }
        }
        // Repeating a cancel never extends the answer window of the first.
        if (sending_ == Kind::cancel && awaiting_turn_ != sending_turn_) {
            awaiting_turn_ = sending_turn_;
            ack_due_ = plus(writing_.observed, 1'000'000);
        }
        session_.written(generation_, sending_, sending_turn_, writing_.observed);
    } else if (sending_ == Kind::goodbye) {
        close(1000, State::off);
    }
}

char *Client::storage(std::size_t index) noexcept {
    MIKROBI_REQUIRE(index < queue_.size());
    if (index < media_.size()) {
        return media_[index].data();
    }
    index -= media_.size();
    return index < controls_.size() ? controls_[index].data()
                                    : urgent_[index - controls_.size()].data();
}

bool Client::purge(std::uint32_t turn, bool upload_only) noexcept {
    const auto matches = [turn, upload_only](Kind kind, auto id, auto stream) {
        return turn == id && (upload_only ? upload(kind, stream) : !urgent(kind));
    };
    const auto withdraw = [this, turn](Kind kind, std::uint32_t stream) {
        if (stream) {
            session_.stream_open(generation_, turn, stream, OpenResult::withdrawn);
        }
        if (kind == Kind::turn_open) {
            pending_open_ = 0;
            session_.turn_open(generation_, turn, OpenResult::withdrawn);
        }
    };
    if (unsent_ && !taken() && matches(sending_, sending_turn_, sending_stream_)) {
        if (writing_.busy || writing_.done) {
            return false;
        }
        withdraw(sending_, sending_stream_);
        clear_tx();
    }
    for (auto &item : queue_) {
        if (matches(item.kind, item.turn, item.stream)) {
            withdraw(item.kind, item.stream);
            item = {};
        }
    }
    return true;
}

void Client::close_upload(std::uint32_t turn, Time received) noexcept {
    if (turn > closed_upload_turn_) {
        closed_upload_turn_ = turn;
        if (!purge(turn, true)) {
            abort(generation_, received);
        }
    }
}

Status Client::cancel_turn(std::uint32_t turn, Time detected, bool withdraw) noexcept {
    if (turn < fenced_turn_) {
        return Status::stale;
    }
    auto now = clock_.now().us;
    if (detected > now) {
        return Status::invalid;
    }
    // hal-v1.0 cannot separately recall a loan with unknown byte progress.
    if ((!withdraw && now >= abort_trigger(plus(detected, abort_budget))) || !purge(turn, false)) {
        abort(generation_, detected);
        return Status::cancelled;
    }
    if (!withdraw) {
        fenced_turn_ = turn;
    }
    return Status::ok;
}

Status Client::enqueue(Time socket_id, Kind kind, Bytes data, std::uint32_t turn, Time detected,
                       std::uint32_t stream) noexcept {
    if (socket_id != generation_ || state_ != State::ready || ending_) {
        return Status::stale;
    }
    const auto limit = kind == Kind::media ? packet_cap_ : urgent(kind) ? urgent_limit : text_limit;
    if (data.empty() || data.size() > limit ||
        (!turn && (upload(kind, stream) || urgent(kind) || kind == Kind::turn_open)) ||
        (stream && (!(stream & 1U) || (kind != Kind::stream_open && kind != Kind::turn_open))) ||
        (!stream && kind == Kind::stream_open) || (kind == Kind::turn_open && pending_open_)) {
        return Status::invalid;
    }
    Time due = 0;
    if (urgent(kind)) {
        const bool withdraw = kind == Kind::cancel && pending_open_ == turn;
        const auto status = cancel_turn(turn, detected, withdraw);
        if (status != Status::ok || withdraw) {
            return status;
        }
        due = plus(detected, abort_budget);
        if (kind == Kind::cancelled && reply_due_) {
            due = std::min(due, reply_due_);
            reply_due_ = 0;
        }
    } else if (turn &&
               (turn <= fenced_turn_ || (upload(kind, stream) && turn <= closed_upload_turn_))) {
        return Status::stale;
    }
    return queue({0, due, kind, turn, stream, data.size()}, data, detected);
}

Status Client::queue(Item item, Bytes data, Time detected) noexcept {
    const bool media = item.kind == Kind::media;
    const auto first = media ? 0 : media_.size() + (urgent(item.kind) ? controls_.size() : 0);
    const auto last = first + (media               ? media_.size()
                               : urgent(item.kind) ? urgent_.size()
                                                   : controls_.size());
    // The active frame still consumes one slot until the last byte is taken.
    bool reserve = media && unsent_ && sending_ == Kind::media;
    for (auto i = first; i < last; ++i) {
        if (!queue_[i].order) {
            if (reserve) {
                reserve = false;
                continue;
            }
            std::memcpy(storage(i), data.data(), data.size());
            item.order = ++order_;
            queue_[i] = item;
            if (item.kind == Kind::turn_open) {
                pending_open_ = item.turn;
            }
            if (item.kind == Kind::goodbye) {
                ending_ = true;
                wanted_ = false;
            }
            return Status::ok;
        }
    }
    ++counts_.overflow;
    if (urgent(item.kind)) {
        abort(generation_, detected);
    }
    return Status::busy;
}

void Client::write_next() noexcept {
    const auto now = clock_.now().us;
    auto first = queue_.size();
    for (std::size_t i = 0; i < queue_.size(); ++i) {
        const auto &item = queue_[i];
        if (item.order && (first == queue_.size() || item.order < queue_[first].order)) {
            first = i;
        }
    }
    const bool cancel_pending = std::any_of(queue_.begin(), queue_.end(), [](const Item &item) {
        return item.order && urgent(item.kind);
    });
    if (reply_ && !cancel_pending) {
        reply_ = false;
        frame(Opcode::pong, {pong_.data(), pong_size_}, plus(now, write_budget));
    } else if (first != queue_.size()) {
        const auto item = queue_[first];
        queue_[first] = {};
        sending_ = item.kind;
        sending_turn_ = item.turn;
        sending_stream_ = item.stream;
        frame(item.kind == Kind::media ? Opcode::binary : Opcode::text, {storage(first), item.size},
              item.due ? item.due : plus(now, write_budget));
    } else if (state_ == State::ready && !pong_due_ && now - idle_ >= 20'000'000) {
        if (!session_.random(reinterpret_cast<std::uint8_t *>(challenge_.data()),
                             challenge_.size())) {
            retire(State::denied, now);
            return;
        }
        ping_writing_ = true;
        frame(Opcode::ping, {challenge_.data(), challenge_.size()}, plus(now, write_budget));
    }
}
} // namespace mikrobi::wss
