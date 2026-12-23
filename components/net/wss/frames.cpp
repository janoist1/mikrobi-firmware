#include "mikrobi/contract/contract.hpp"
#include "mikrobi/wss/client.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace mikrobi::wss {
namespace {
using detail::Opcode;
bool utf8(Bytes text) {
    unsigned pending = 0;
    std::uint32_t point = 0, minimum = 0;
    for (char c : text) {
        const auto b = static_cast<unsigned char>(c);
        if (pending) {
            if ((b & 192) != 128) {
                return false;
            }
            point = (point << 6) | (b & 63);
            if (--pending == 0 &&
                (point < minimum || point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff))) {
                return false;
            }
        } else if (b >= 128) {
            if (b < 194 || b > 244) {
                return false;
            }
            pending = b < 224 ? 1 : b < 240 ? 2 : 3;
            point = b & (63U >> pending);
            minimum = pending == 1 ? 128 : pending == 2 ? 2048 : 65536;
        }
    }
    return pending == 0;
}
std::uint16_t close_number(Bytes body) {
    if (body.empty()) {
        return 0;
    }
    return static_cast<std::uint16_t>(static_cast<unsigned char>(body[0]) * 256 +
                                      static_cast<unsigned char>(body[1]));
}
bool valid_close(std::uint16_t code) {
    return (code >= 1000 && code <= 1014 && code != 1004 && code != 1005 && code != 1006) ||
           (code >= 3000 && code < 5000);
}
} // namespace

namespace detail {
void Decoder::reset() noexcept {
    part_ = Part::first;
    kind_ = Opcode::continuation;
    used_ = 0;
}

Frame Decoder::feed(std::uint8_t b, std::size_t binary_limit) noexcept {
    MIKROBI_REQUIRE(binary_limit <= packet_limit);
    switch (part_) {
    case Part::first: {
        code_ = static_cast<Opcode>(b & 15);
        final_ = (b & 128) != 0;
        const bool start = code_ == Opcode::text || code_ == Opcode::binary;
        const bool continuation = code_ == Opcode::continuation;
        const bool control = code_ >= Opcode::close && code_ <= Opcode::pong;
        if ((b & 112) ||
            (control ? !final_
                     : (!start && !continuation) || (start != (kind_ == Opcode::continuation)))) {
            return {{}, {}, 1002};
        }
        if (start) {
            kind_ = code_;
        }
        part_ = Part::size;
        break;
    }
    case Part::size:
        if (b >= 128 || (code_ >= Opcode::close && b > 125)) {
            return {{}, {}, 1002};
        }
        if (b < 126) {
            return length(b, binary_limit);
        }
        remaining_ = 0;
        count_ = b == 126 ? 2 : 8;
        part_ = b == 126 ? Part::short_size : Part::long_size;
        break;
    case Part::short_size:
    case Part::long_size:
        if (count_ == 8 && b >= 128) {
            return {{}, {}, 1002};
        }
        remaining_ = std::min<std::size_t>(65536, remaining_ * 256 + b);
        if (--count_ == 0) {
            if (remaining_ < (part_ == Part::short_size ? 126U : 65536U)) {
                return {{}, {}, 1002};
            }
            return length(remaining_, binary_limit);
        }
        break;
    case Part::body:
        if (code_ >= Opcode::close) {
            control_[count_++] = static_cast<char>(b);
        } else {
            message_[used_++] = static_cast<char>(b);
        }
        if (--remaining_ == 0) {
            return finish();
        }
        break;
    }
    return {};
}

Frame Decoder::length(std::size_t n, std::size_t binary_limit) noexcept {
    if (code_ < Opcode::close) {
        const auto limit = kind_ == Opcode::binary ? binary_limit : text_limit;
        if (used_ > limit || n > limit - used_) {
            return {{}, {}, 1009};
        }
    }
    remaining_ = n;
    count_ = 0;
    part_ = Part::body;
    return n ? Frame{} : finish();
}
Frame Decoder::finish() noexcept {
    part_ = Part::first;
    if (code_ >= Opcode::close) {
        Bytes body(control_.data(), count_);
        if (code_ == Opcode::close && count_) {
            if (count_ == 1 || !valid_close(close_number(body))) {
                return {{}, {}, 1002};
            }
            if (!utf8(body.substr(2))) {
                return {{}, {}, 1007};
            }
        }
        return {code_, body};
    }
    if (!final_) {
        return {};
    }
    Frame out{kind_, {message_.data(), used_}};
    reset();
    if (out.code == Opcode::text && !utf8(out.data)) {
        return {{}, {}, 1007};
    }
    return out;
}
} // namespace detail

void Client::frame(Opcode code, Bytes payload, Time deadline) noexcept {
    MIKROBI_REQUIRE(!writing_.busy && !unsent_ && payload.size() <= text_limit);
    auto *out = tx_.data;
    out[0] = 128U | static_cast<std::uint8_t>(code);
    auto n = payload.size();
    std::size_t base = 2;
    if (n >= 126) {
        out[1] = 254;
        out[2] = static_cast<std::uint8_t>(n >> 8);
        out[3] = static_cast<std::uint8_t>(n);
        base = 4;
    } else {
        out[1] = 128U | static_cast<std::uint8_t>(n);
    }
    if (n) {
        std::memcpy(out + base + 4, payload.data(), n);
    }
    if (!session_.random(out + base, 4)) {
        const bool refused = state_ == State::closing && next_ == State::denied;
        retire(ending_ && !refused ? State::off : State::denied, clock_.now().us);
        return;
    }
    for (std::size_t i = 0; i < n; ++i) {
        out[base + 4 + i] ^= out[base + i % 4];
    }
    unsent_ = base + 4 + n;
    write_due_ = deadline;
    MIKROBI_ENSURE(unsent_ <= tx_.buffer.bytes);
}

void Client::input() noexcept {
    if (state_ != State::ready && state_ != State::hello && state_ != State::upgrading) {
        return;
    }
    if (held_) {
        message(true, *std::exchange(held_, std::nullopt));
        feed();
        return;
    }
    if (!reading_.done) {
        return;
    }
    reading_.done = false;
    if (state_ == State::hello && reading_.observed >= phase_due_) {
        check_time();
        return;
    }
    const auto &event = reading_.value;
    if (event.result.status != hal::Status::ok || !(event.buffer == rx_.buffer.handle) ||
        event.bytes == 0 || event.bytes > rx_.buffer.bytes || event.bytes > text_limit) {
        fail(event.result.status);
        return;
    }
    idle_ = received_ = reading_.observed;
    fed_ = early_ = 0;
    looked_ = false;
    feed();
}

// Stops behind a held message. The rest of the read stays in the receive slot.
void Client::feed() noexcept {
    while (fed_ < reading_.value.bytes && !held_ && state_ != State::closing &&
           state_ != State::draining) {
        const auto b = rx_.data[fed_++];
        if (state_ == State::upgrading) {
            response_[response_size_++] = static_cast<char>(b);
            // An overlong response is never accepted, but its status still counts.
            const bool full = response_size_ == response_.size();
            if (full || (response_size_ >= 4 &&
                         Bytes(response_.data() + response_size_ - 4, 4) == "\r\n\r\n")) {
                upgrade();
            }
        } else {
            dispatch(decoder_.feed(b, packet_cap_));
        }
    }
}

void Client::keep(Bytes bytes) noexcept {
    if (yielding_ || awaiting_turn_) {
        return;
    }
    MIKROBI_REQUIRE(bytes.size() <= waiting_.size());
    std::memmove(waiting_.data(), bytes.data(), bytes.size());
    held_ = Bytes(waiting_.data(), bytes.size());
    if (looked_) {
        return;
    }
    looked_ = true;
    look_ahead();
    if (early_ && held_ && state_ == State::ready) {
        message(true, *std::exchange(held_, std::nullopt));
    }
}

// The decoder is between two messages here, and it starts there again afterwards.
void Client::look_ahead() noexcept {
    for (auto next = fed_; next < reading_.value.bytes && !early_;) {
        const auto event = decoder_.feed(rx_.data[next++], packet_cap_);
        if (event.error || event.code == Opcode::close) {
            break; // Handled in its place.
        }
        if (event.code == Opcode::pong) {
            dispatch(event);
        } else if (event.code == Opcode::text && session_.overtakes(event.data)) {
            early_ = next;
            message(false, event.data);
        }
    }
    decoder_.reset();
}

// The turn is lost with the held message, so its other messages mean nothing any more. A
// refusal or a delay for the next attempt still does.
void Client::verdict() noexcept {
    held_.reset();
    while (fed_ < reading_.value.bytes && state_ == State::ready) {
        const auto event = decoder_.feed(rx_.data[fed_++], packet_cap_);
        if (event.error || event.code == Opcode::close) {
            dispatch(event);
        } else if (event.code == Opcode::text) {
            const auto last = session_.before_hello(event.data);
            if (last.action == Action::deny || last.retry_ms) {
                close(last.close_code, last.action == Action::deny ? State::denied : State::waiting,
                      Time{last.retry_ms} * 1000);
            }
        }
    }
}

void Client::dispatch(detail::Frame event) noexcept {
    if (event.error) {
        close(event.error, State::waiting);
        return;
    }
    switch (event.code) {
    case Opcode::continuation:
        return;
    case Opcode::ping:
        reply_ = true;
        pong_size_ = event.data.size();
        std::copy(event.data.begin(), event.data.end(), pong_.begin());
        break;
    case Opcode::pong:
        if (reading_.observed < pong_due_ &&
            event.data == Bytes(challenge_.data(), challenge_.size())) {
            pong_due_ = 0;
        }
        break;
    case Opcode::close: {
        // 1002 covers unsupported_profile, but only an answer to our offer can
        // mean that. The error message ahead of the close is best effort.
        const auto code = close_number(event.data);
        const bool offered = state_ == State::hello && hello_written_;
        close(code, code == 1008 || (code == 1002 && offered) ? State::denied : State::waiting);
        break;
    }
    case Opcode::text:
    case Opcode::binary:
        if (fed_ == early_) {
            return;
        }
        message(event.code == Opcode::binary, event.data);
        break;
    }
}

void Client::message(bool binary, Bytes bytes) noexcept {
    const auto received = received_;
    if (ack_due_ && received >= ack_due_) {
        retire(State::waiting, clock_.now().us);
        return;
    }
    if (state_ == State::hello && binary) {
        close(1002, State::waiting);
        return;
    }
    // Completions are handled in delivery order, so an answer that overtook
    // the last byte of its request still finds that request unwritten.
    MIKROBI_INVARIANT((ack_due_ != 0) == (awaiting_turn_ != 0));
    const bool early = state_ == State::hello && !hello_written_;
    const auto decision = early ? session_.before_hello(bytes) : session_.message(binary, bytes);
    if (decision.action == Action::deny || decision.action == Action::retry) {
        close(decision.close_code, decision.action == Action::deny ? State::denied : State::waiting,
              Time{decision.retry_ms} * 1000);
        return;
    }
    if (state_ == State::ready && binary && decision.action == Action::hold) {
        keep(bytes);
        return;
    }
    if (state_ == State::ready && decision.action == Action::accept) {
        if (awaiting_turn_ && decision.acknowledged_turn == awaiting_turn_) {
            ack_due_ = awaiting_turn_ = 0;
        }
        if (decision.fence_turn && cancel_turn(decision.fence_turn, received) == hal::Status::ok &&
            !reply_due_) {
            reply_due_ = detail::plus(received, detail::abort_budget);
        }
        if (decision.closed_upload_turn && state_ == State::ready) {
            close_upload(decision.closed_upload_turn, received);
        }
        return;
    }
    if (early || state_ != State::hello || decision.action != Action::confirmed) {
        close(1002, State::waiting);
        return;
    }
    if (decision.payload_cap < 512 || decision.payload_cap > 1275) {
        close(1002, State::denied); // NEG-3, unsupported_profile
        return;
    }
    packet_cap_ = 16U + decision.payload_cap;
    state_ = State::ready;
    ready_at_ = received;
    power(false);
}

void Client::close(std::uint16_t code, State after, Time delay) noexcept {
    const auto now = clock_.now().us;
    if (!taken() && (writing_.busy || writing_.done)) {
        // A failed send or an unresolved loan leaves no usable frame boundary.
        retire(after, now, delay);
        return;
    }
    state_ = State::closing;
    power(false);
    // The peer owes no more replies. Keep local abort obligations intact.
    ack_due_ = pong_due_ = 0;
    awaiting_turn_ = 0;
    next_ = after;
    delay_ = delay;
    phase_due_ = detail::plus(now, detail::write_budget);
    if (taken()) {
        pending_close_ = code;
        write_due_ = std::min(write_due_, phase_due_);
        return;
    }
    clear_tx();
    write_close(code);
}

void Client::write_close(std::uint16_t code) noexcept {
    pending_close_.reset();
    const char body[] = {static_cast<char>(code >> 8), static_cast<char>(code)};
    frame(Opcode::close, {body, code ? 2U : 0U}, phase_due_);
}
} // namespace mikrobi::wss
