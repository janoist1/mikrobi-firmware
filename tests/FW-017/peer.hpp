#pragma once
#include "buffer_pool.hpp"
#include "clocks.hpp"
#include "mikrobi/wire/event.hpp"
#include "mikrobi/wss/client.hpp"
#include <doctest.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace fixture {
using namespace mikrobi;
using namespace mikrobi::wss;
using hal::Status;
inline constexpr Bytes upgrade =
    "HTTP/1.1 101 Switching Protocols\r\nConnection: keep-alive, UpGrAdE\r\n"
    "uPgRaDe: WebSocket\r\nSec-WebSocket-Protocol: mikrobi.v1\r\n"
    "Sec-WebSocket-Accept: Bz3qJYTGdOe8gUSpLosEdiLKDrk=\r\n\r\n";
inline constexpr Bytes ack =
    R"({"type":"hello_ack","sid":"s","v":1,"minor":0,"up":20,"down":60,"max_payload":512,)"
    R"("caps":["half_duplex","cancel","playout"],"utc_ms":0,"resume_state":"fresh"})";

inline std::string packet(unsigned first, Bytes body) {
    std::string out(1, static_cast<char>(first));
    if (body.size() >= 126) {
        out += char(126);
        out += static_cast<char>(body.size() >> 8);
    }
    out += static_cast<char>(body.size());
    out += body;
    return out;
}

struct Receipt {
    Time socket{};
    Kind kind{};
    std::uint32_t turn{};
    Time completed{};
};
struct App final : Session {
    bool power{}, entropy{true}, negotiated{}, bad_token{};
    unsigned holds{}, releases{}, tokens{};
    unsigned acknowledgements{}, committed{}, withdrawn{};
    unsigned streams_committed{}, streams_withdrawn{};
    std::uint32_t stream_turn{}, stream_id{};
    Time stream_socket{};
    Time opened_on{};
    std::uint32_t opened_turn{};
    std::uint8_t seed{};
    wire::Codec codec;
    wire::Hello offer{};
    std::array<char, text_limit> offer_text{};
    std::size_t offer_size{};
    std::vector<std::string> messages;
    std::vector<Receipt> receipts;
    std::optional<Decision> forced; // Stands in for a faulty session.
    bool full{};                    // Hold every binary message until a peer cancel.
    unsigned offers{}, cancels{};   // Held offers, and peer cancels.
    std::string token = std::string(9, 'x');

    void handshake_power(bool hold) noexcept override {
        power = hold;
        ++(hold ? holds : releases);
    }
    Bytes bearer() noexcept override {
        ++tokens;
        return bad_token ? Bytes{"\r\n"} : Bytes{token};
    }
    bool random(std::uint8_t *out, std::size_t n) noexcept override {
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = static_cast<std::uint8_t>(i + (n == 16 ? 0 : seed));
        }
        ++seed;
        return entropy;
    }
    Bytes hello() noexcept override {
        negotiated = false;
        offer.board = "sim";
        offer.build = "test";
        codec.encode(wire::Sender::device, {"sim", {}}, {{}, 0, 0, offer}, offer_text.data(),
                     offer_text.size(), offer_size);
        return {offer_text.data(), offer_size};
    }
    void turn_open(Time socket, std::uint32_t turn, OpenResult result) noexcept override {
        opened_on = socket;
        opened_turn = turn;
        ++(result == OpenResult::committed ? committed : withdrawn);
    }
    void stream_open(Time socket, std::uint32_t turn, std::uint32_t stream,
                     OpenResult result) noexcept override {
        stream_socket = socket;
        stream_turn = turn;
        stream_id = stream;
        ++(result == OpenResult::committed ? streams_committed : streams_withdrawn);
    }
    Decision before_hello(Bytes bytes) noexcept override { return negotiate(false, bytes, true); }
    void written(Time socket, Kind kind, std::uint32_t turn, Time completed) noexcept override {
        receipts.push_back({socket, kind, turn, completed});
    }
    bool cancel_written(std::uint32_t turn) const {
        return std::any_of(receipts.begin(), receipts.end(), [turn](const Receipt &r) {
            return r.kind == Kind::cancel && r.turn == turn;
        });
    }
    Decision message(bool binary, Bytes bytes) noexcept override {
        if (forced) {
            return *forced;
        }
        if (negotiated) {
            if (!binary && (bytes == "endpoint" || bytes == "timeout")) {
                return {Action::accept, 0, 0, 0, 0, 0, 1};
            }
            if (!binary && bytes == "cancel") {
                ++cancels;
                full = false;
                return {Action::accept, 0, 0, 0, 1};
            }
            if (!binary && (bytes == "cancelled" || bytes == "other")) {
                const auto turn = bytes == "cancelled" ? 1U : 2U;
                if (cancel_written(turn)) {
                    ++acknowledgements;
                }
                // Return the decoded ID so the writer also checks eligibility.
                return {Action::accept, 0, 0, 0, 0, turn};
            }
            if (binary && full) {
                ++offers;
                return {Action::hold};
            }
            messages.emplace_back(bytes);
            return {};
        }
        return negotiate(binary, bytes, false);
    }
    bool overtakes(Bytes text) noexcept override { return text == "cancel"; }
    Decision negotiate(bool binary, Bytes bytes, bool terminal_only) noexcept {
        wire::Event event;
        const auto status = binary ? wire::Status::invalid_media
                                   : codec.decode(wire::Sender::server, {}, bytes, event);
        if (status != wire::Status::accept) {
            return {status == wire::Status::unsupported_profile ? Action::deny : Action::retry,
                    1002};
        }
        if (auto *error = std::get_if<wire::Error>(&event.body)) {
            if (!error->fatal) {
                return {Action::retry, 1002};
            }
            if (error->code == "overload") {
                return {Action::retry, 1013, error->retry_ms.value_or(0)};
            }
            if (error->code == "policy") {
                return {Action::deny, 1008};
            }
            return {error->code == "unsupported_profile" ? Action::deny : Action::retry, 1002};
        }
        if (terminal_only) {
            return {Action::retry, 1002};
        }
        auto *profile = std::get_if<wire::Ack>(&event.body);
        if (!profile) {
            return {Action::retry, 1002};
        }
        negotiated = wire::confirm(offer, event.sid, *profile) == wire::Status::accept;
        return negotiated ? Decision{Action::confirmed, 0, 0,
                                     static_cast<std::uint16_t>(profile->max_payload)}
                          : Decision{Action::deny, 1002};
    }
};

inline hal::TlsEndpoint endpoint() {
    hal::TlsEndpoint ep;
    ep.port = 8443;
    constexpr char dns[] = "fixture.invalid";
    std::copy_n(dns, sizeof(dns), ep.host.begin());
    return ep;
}
struct Transfer {
    hal::Request request;
    hal::Buffer buffer;
    hal::Receiver<hal::BufferCompletion> receiver;
};

struct Peer final : hal::Network {
    host::SteppedClock clock;
    host::BufferPool pool{1, 2, send_capacity};
    Transfer tx{}, rx{};
    hal::Receiver<hal::ConnectResult> tls{};
    hal::Receiver<hal::Completion> fence{};
    hal::Request opening{}, closing{};
    hal::TlsResumption type{};
    Status write_status{Status::ok}, read_status{Status::ok}, validation{Status::ok},
        admission{Status::ok}, abort_result{Status::ok};
    std::string output, input;
    bool blocked{}, delay{}, invalid{}, stalled_connect{};
    Time retired{}, connects{}, aborts{}, after_delivery{};
    bool hold_fence{}, write_first{};
    Time cancel_cost{};
    Time after_fence{}, before_delivery{};
    hal::Operation last{};
    std::uint32_t chunk = send_capacity, write_chunk = send_capacity;

    Slot slot(std::uint16_t i) {
        auto b = pool.buffer(i);
        return {b, pool.core_data(b.handle)};
    }
    void check(hal::Operation op) {
        invalid |= op.generation.value <= retired || op.generation.value < last.generation.value ||
                   (op.generation.value == last.generation.value && op.sequence <= last.sequence) ||
                   op.sequence == 0;
        last = op;
    }
    Status connect(hal::Request r, const hal::TlsEndpoint &ep,
                   hal::Receiver<hal::ConnectResult> done) noexcept override {
        check(r.operation);
        invalid |= ep.host != endpoint().host || ep.port != 8443 || tx.receiver.notify ||
                   rx.receiver.notify || fence.notify;
        ++connects;
        opening = r;
        tls = done;
        return Status::ok;
    }
    Status submit(Transfer &t, const hal::Request &r, hal::Buffer b,
                  hal::Receiver<hal::BufferCompletion> done) {
        check(r.operation);
        if (admission != Status::ok) {
            return admission;
        }
        if (t.receiver.notify || !pool.valid(b) || !pool.acquire(b.handle)) {
            invalid = true;
            return Status::busy;
        }
        t = {r, b, done};
        return Status::ok;
    }
    Status send(hal::Request r, hal::Buffer b,
                hal::Receiver<hal::BufferCompletion> done) noexcept override {
        return submit(tx, r, b, done);
    }
    Status receive(hal::Request r, hal::Buffer b,
                   hal::Receiver<hal::BufferCompletion> done) noexcept override {
        return submit(rx, r, b, done);
    }
    void cancel(hal::Generation through) noexcept override {
        clock.advance(cancel_cost);
        cancel_cost = 0;
        retired = std::max(retired, through.value);
    }
    Status abort(hal::Request r, hal::Generation through,
                 hal::Receiver<hal::Completion> done) noexcept override {
        check(r.operation);
        invalid |= through.value != opening.operation.generation.value ||
                   through.value >= r.operation.generation.value;
        ++aborts;
        closing = r;
        if (abort_result == Status::ok) {
            cancel(through);
            fence = done;
        }
        return abort_result;
    }
    void advance(Transfer &t, bool sending) {
        if (!t.receiver.notify) {
            return;
        }
        const auto op = t.request.operation;
        const bool cancelled = op.generation.value <= retired;
        if (!cancelled && (sending ? blocked : input.empty())) {
            return;
        }
        auto n = std::min({chunk, t.buffer.bytes, sending ? write_chunk : chunk});
        auto *data = reinterpret_cast<char *>(pool.port_data(t.buffer.handle));
        if (cancelled) {
            n = 0;
        } else if (sending) {
            output.append(data, n);
        } else {
            n = static_cast<std::uint32_t>(std::min<std::size_t>(n, input.size()));
            std::memcpy(data, input.data(), n);
            input.erase(0, n);
        }
        pool.release(t.buffer.handle);
        auto status = sending ? write_status : read_status;
        t.receiver.notify(t.receiver.context,
                          {{op, cancelled ? Status::cancelled : status}, t.buffer.handle, n});
        t = {};
    }
    void poll() noexcept override {
        if (delay) {
            return;
        }
        if (tls.notify && (!stalled_connect || retired >= opening.operation.generation.value)) {
            tls.notify(tls.context, {{opening.operation, validation}, type});
            tls = {};
        }
        clock.advance(before_delivery);
        before_delivery = 0;
        if (write_first) {
            advance(tx, true);
        }
        advance(rx, false);
        if (!write_first) {
            advance(tx, true);
        }
        clock.advance(after_delivery);
        after_delivery = 0;
        if (fence.notify && !hold_fence) {
            const auto outcome =
                closing.deadline.expired(clock.now()) ? Status::timed_out : Status::ok;
            fence.notify(fence.context, {closing.operation, outcome});
            clock.advance(after_fence);
            fence = {};
        }
    }
};

struct Robot {
    Peer peer;
    App app;
    Client client{peer, peer.clock, app, endpoint(), peer.slot(0), peer.slot(1)};
    ~Robot() {
        peer.delay = false;
        peer.hold_fence = false;
        client.stop();
        pump();
        CHECK_FALSE(peer.invalid);
        CHECK_FALSE(app.power);
        CHECK(app.holds == app.releases);
        CHECK(client.state() == State::off);
    }
    void pump(unsigned n = 6) {
        for (unsigned i = 0; i < n; ++i) {
            client.poll();
        }
    }
    void step(Time us) {
        peer.clock.advance(us);
        pump();
    }
    void begin() {
        client.start();
        pump();
    }
    void ready() {
        begin();
        peer.input = upgrade;
        pump();
        REQUIRE(client.state() == State::hello);
        peer.input = packet(129, ack);
        pump();
        REQUIRE(client.state() == State::ready);
        peer.output.clear();
    }
    // Return only a boolean to assertions. Never dump a header or message.
    bool take(unsigned opcode, Bytes expected) {
        auto &s = peer.output;
        const auto header = packet(128 + opcode, expected);
        const std::size_t base = header.size() - expected.size();
        if (s.size() < header.size() + 4 || s[0] != header[0] ||
            static_cast<unsigned char>(s[1]) != (128U | static_cast<unsigned char>(header[1])) ||
            s.compare(2, base - 2, header, 2, base - 2) != 0) {
            return false;
        }
        for (std::size_t i = 0; i < expected.size(); ++i) {
            if ((s[base + 4 + i] ^ s[base + i % 4]) != expected[i]) {
                return false;
            }
        }
        s.erase(0, header.size() + 4);
        return true;
    }
};
} // namespace fixture
