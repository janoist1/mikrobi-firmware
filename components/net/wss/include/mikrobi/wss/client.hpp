#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/network.hpp"

namespace mikrobi::wss {
using Bytes = std::string_view;
using Time = std::uint64_t;
inline constexpr std::size_t text_limit = 8192, packet_limit = 16 + 1275;
inline constexpr std::size_t send_capacity = text_limit + 8;
// A cancel or cancelled carries only identifiers and counts.
inline constexpr std::size_t urgent_limit = 512;
// The longest Retry-After or retry_ms that is honored. PROTOCOL sets no bound,
// and a mistaken value must not keep the robot offline.
inline constexpr Time delay_limit = 3'600'000'000;

enum class State { off, waiting, connecting, upgrading, hello, ready, closing, draining, denied };
enum class Action { accept, confirmed, retry, deny, hold };
enum class OpenResult { committed, withdrawn };
enum class Kind { control, media, cancel, cancelled, goodbye, turn_open, stream_open, upload };
struct Decision {
    Action action{};
    std::uint16_t close_code{};
    std::uint32_t retry_ms{};
    std::uint16_t payload_cap{};
    // On a validated peer cancel, fence before this poll can write more media.
    // The session supplies the matching cancelled control after local cleanup.
    std::uint32_t fence_turn{};
    // Only a validated cancelled from this session can answer a written cancel.
    std::uint32_t acknowledged_turn{};
    // Validated endpoint or timeout. TRN-3 allows just one upload per turn.
    // Drop its pending messages before writer selection and allow the reply.
    std::uint32_t closed_upload_turn{};
};
struct Counts {
    Time full{}, resumed{}, unknown{}, overflow{}, abort_failures{};
};

// Bind one authorized endpoint and its runtime bearer together. Provide fresh
// unpredictable bytes for each call. Hooks are bounded, nonblocking and nonreentrant.
// Hold the handshake power override until release, restoring the prior setting.
// hello() returns the current encoded offer. Views survive until the next hook.
// message() borrows one complete message only for the call. Use FW-018 to
// decode and confirm against the offer. Only a valid ack returns confirmed.
// Map only policy and unsupported_profile to deny. Map overload to retry with
// retry_ms and every other fatal error to retry with its ERR-1 close number.
struct Session {
    virtual ~Session() = default;
    virtual bool random(std::uint8_t *out, std::size_t length) noexcept = 0;
    virtual Bytes bearer() noexcept = 0;
    virtual void handshake_power(bool hold) noexcept = 0;
    virtual Bytes hello() noexcept = 0;
    // A receive callback before the final hello write callback is early,
    // even on the same clock tick. Validate without installing an ack.
    // Only a fatal error may select a terminal outcome. Also called for the text that
    // was read behind a held message when a write has failed. It carries the live sid.
    virtual Decision before_hello(Bytes bytes) noexcept = 0;
    // For this generation's new turn, consume its IDs on the first socket
    // byte or release them on local withdrawal. Transport loss ends all IDs.
    virtual void turn_open(Time socket_id, std::uint32_t turn, OpenResult result) noexcept = 0;
    // Each listen_open also resolves its upload ID exactly once on first
    // byte or withdrawal, independently of any preceding turn reservation.
    virtual void stream_open(Time socket_id, std::uint32_t turn, std::uint32_t stream,
                             OpenResult result) noexcept = 0;
    // The socket took the last byte of a cancel or cancelled. Called once per
    // control in callback order, so ahead of any message() that can answer it.
    // completed is when that callback was observed. Never called for a control
    // that was withdrawn or failed, nor once a close or abort ended the session.
    virtual void written(Time socket_id, Kind kind, std::uint32_t turn,
                         Time completed) noexcept = 0;
    // A cancelled ahead of written() for its cancel answers nothing. No
    // application message observed at or beyond the FEN-8 cutoff is delivered.
    // hold refuses one binary message of a ready session for now and leaves no
    // trace of it. The client then reads nothing more, keeps what it has read
    // behind it, and offers the same message again on every poll until it is
    // taken. Everything behind it waits, so the session has to bound the hold.
    // Only a pong and what overtakes() names pass. Our own cancel ends every
    // hold: what was read before its written() comes before it, and until the
    // answer a refused message is dropped.
    virtual Decision message(bool binary, Bytes bytes) noexcept = 0;
    // A text message of the same read waits behind a held one. True for a cancel of
    // the live turn, which message() then gets at once, ahead of what is held. Leave
    // no trace here. Everything else keeps its place.
    virtual bool overtakes(Bytes text) noexcept = 0;
};

// Two distinct, stable HAL pool mappings dedicated to this owner. Receive
// requires at least one byte, send requires send_capacity. Neither slot may
// be accessed during a loan, even after cancellation, until its callback.
struct Slot {
    hal::Buffer buffer;
    std::uint8_t *data{};
};

namespace detail {
constexpr Time plus(Time start, Time delta) noexcept {
    return delta > UINT64_MAX - start ? UINT64_MAX : start + delta;
}
inline constexpr Time abort_budget = 100'000, write_budget = 250'000;
enum class Opcode : std::uint8_t { continuation, text, binary, close = 8, ping, pong };
struct Frame {
    Opcode code{};
    Bytes data{};
    std::uint16_t error{};
};

// Feed in order. Only FIN publishes a message. Controls never touch the
// fragmented payload. After error discard the stream. Returned views last
// until the next byte. Reset on each new connection.
class Decoder {
  public:
    Frame feed(std::uint8_t byte, std::size_t binary_limit) noexcept;
    void reset() noexcept;

  private:
    Frame length(std::size_t n, std::size_t binary_limit) noexcept;
    Frame finish() noexcept;
    std::array<char, text_limit> message_{};
    std::array<char, 125> control_{};
    std::size_t used_{}, count_{}, remaining_{};
    enum class Part { first, size, short_size, long_size, body } part_{};
    Opcode kind_{}, code_{};
    bool final_{};
};
} // namespace detail

// One serialized I/O owner, fresh exclusive Network, provision off stack.
// start -> waiting -> connecting -> upgrading -> hello -> ready. Every exit
// from a live attempt drains before retry or shutdown. Only corrected policy
// can rearm denied. A peer close 1008, unsupported_profile, and before ready a
// refused upgrade, trust failure or peer close 1002 that answers the offer
// deny. Without entropy no attempt is safe, so that denies too. Any other
// malformed frame, close or loss retries with backoff. Poll through drain before destruction and at
// all deadlines. No generation, operation or clock wrap within a port lifetime.
class Client {
  public:
    Client(hal::Network &net, const hal::MonotonicClock &clock, Session &session,
           const hal::TlsEndpoint &endpoint, Slot tx, Slot rx) noexcept;
    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;
    ~Client();

    // start is idempotent. Explicitly stop and start after correcting a denial.
    // The latest of start, stop and an accepted goodbye decides what follows
    // the current drain, so a start during it reconnects. Only a denial holds.
    // stop also drops a pending server delay, but keeps our own backoff.
    void start() noexcept;
    void stop() noexcept;
    void poll() noexcept;
    State state() const noexcept { return state_; }
    // The latest attempt was denied by an HTTP answer without an upgrade, or by a certificate that
    // is not valid. Somebody may repair the server or the clock, so the owner may start again after
    // a long pause. Every other denial needs a correction on this side, or it ended a session that
    // somebody else has replaced.
    bool server_refused() const noexcept { return refused_; }
    Time generation() const noexcept { return generation_; }
    // When the read ended that brought the message which message() is delivering. A
    // hold does not change it.
    Time received_at() const noexcept { return received_; }
    // Earliest absolute timer wakeup in monotonic microseconds, UINT64_MAX
    // when inactive. A fence past its trigger asks for a repoll every 10 ms.
    // Also poll on enqueue and socket readiness. The owner must keep pumping
    // during drain, even if a fence is late.
    Time next_due() const noexcept;
    Time retry_at() const noexcept { return retry_; }
    const Counts &counts() const noexcept { return counts_; }

    // Only the active generation may abort. Detection and all deadlines are
    // monotonic microseconds. Fence immediately, never restart the 100 ms budget.
    void abort(Time socket_id, Time detected) noexcept;

    // Enqueue copies one FW-018 validated message. Only poll writes. Tag turn
    // data with its nonzero turn, session controls with zero. Three media
    // slots including the active frame (<=180 ms), two independent controls
    // and two slots of urgent_limit only for cancel and cancelled.
    // FIFO across both lanes. Tag silence, speech_* and listen_close as upload.
    // FW-020 owns turn validity and duplicate suppression. On cancel/cancelled
    // supply original detection time. Purge unsent turn work, keep crossed
    // cancels, fence a blocked socket if the control cannot be sent in time.
    // A turn frame is withdrawable until submission. Only confirmed byte
    // progress commits it. Finish committed frames before sending a cancel.
    // An unresolved loan cannot be withdrawn separately under hal-v1.0.
    // From detection reserve wake lag, a ready-queue pass and teardown.
    // The peer's one-second window starts at the final cancel write callback.
    // Tag a new turn as turn_open. For listen_open supply the odd stream ID
    // and use stream_open instead if wake_event already reserved the turn.
    // Cancelling an unseen opener releases only the IDs it would consume.
    // A turn or upload that the peer ended unseen is a peer fault. Its opener
    // returns as withdrawn, but the turn stays fenced. Drop the session then.
    // An accepted goodbye ends in off or denied until the owner starts again.
    hal::Status enqueue(Time socket_id, Kind kind, Bytes data, std::uint32_t turn = 0,
                        Time detected = 0, std::uint32_t stream = 0) noexcept;

  private:
    using Opcode = detail::Opcode;
    struct Item {
        Time order{}, due{};
        Kind kind{};
        std::uint32_t turn{}, stream{};
        std::size_t size{};
    };
    template <class T> struct Pending {
        hal::Operation id{};
        bool busy{}, done{};
        T value{};
        // Observe callback delivery, not the later return from Network::poll.
        Client *owner{};
        Time observed{}, delivery{};
        hal::Receiver<T> arm(hal::Operation operation, Client &client) noexcept;
    };
    hal::Request request(Time deadline) noexcept;
    void connect() noexcept;
    void connected() noexcept;
    void power(bool hold) noexcept;
    void retire(State next, Time detected, Time delay = 0) noexcept;
    void fail(hal::Status status) noexcept;
    void drain() noexcept;
    // Only local teardown carries its original limit into retirement.
    // Peer windows expire at equality and start a fresh cleanup budget.
    Time abort_limit() const noexcept;
    Time timeout() const noexcept;
    bool staged() const noexcept;
    // The socket has bytes of the active frame, including an outcome that
    // is delivered but not handled yet. Such a frame is never withdrawn.
    bool taken() const noexcept;
    // On hello expiry allow the full peer window, then flush 1002 on a
    // writable stream before retrying. Never accept a late hello_ack.
    void check_time() noexcept;
    // Handles one HAL poll in callback order. The only exception is a failed
    // write, which waits for the input beside it.
    void completions() noexcept;
    void receive() noexcept;
    void input() noexcept;
    void feed() noexcept;
    void upgrade() noexcept;
    void dispatch(detail::Frame frame) noexcept;
    void message(bool binary, Bytes bytes) noexcept;
    void keep(Bytes bytes) noexcept;
    // One look at the rest of the read behind the first held message.
    void look_ahead() noexcept;
    // Our write failed. Look for the end of the session behind the held message.
    void verdict() noexcept;
    // Every WebSocket close goes through here, whoever decided it. Retire
    // session timers and the handshake power override. A committed suffix and
    // close share one flush budget, under the write and local abort limits.
    void close(std::uint16_t code, State after, Time delay = 0) noexcept;
    void write_close(std::uint16_t code) noexcept;
    // A false result means an unresolved HAL loan requires stream retirement.
    bool purge(std::uint32_t turn, bool upload_only) noexcept;
    void close_upload(std::uint32_t turn, Time received) noexcept;
    hal::Status queue(Item item, Bytes data, Time detected) noexcept;
    hal::Status cancel_turn(std::uint32_t turn, Time detected, bool withdraw = false) noexcept;
    void write_next() noexcept;
    void send() noexcept;
    void sent() noexcept;
    void frame_sent() noexcept;
    void frame(Opcode code, Bytes payload, Time deadline) noexcept;
    char *storage(std::size_t index) noexcept;
    void clear_tx() noexcept;

    hal::Network &net_;
    const hal::MonotonicClock &clock_;
    Session &session_;
    const hal::TlsEndpoint endpoint_;
    Slot tx_, rx_;
    Counts counts_;
    State state_{State::off}, next_{State::off};
    Time generation_{}, sequence_{}, retry_{}, backoff_{}, phase_due_{}, abort_due_{};
    Time window_{1'000'000}, repoll_{}, idle_{}, pong_due_{}, write_due_{}, delay_{};
    Pending<hal::ConnectResult> connection_;
    Pending<hal::BufferCompletion> reading_, writing_;
    Pending<hal::Completion> fence_;
    Time ack_due_{};
    std::optional<std::uint16_t> pending_close_;
    std::uint32_t pending_open_{};
    std::uint32_t awaiting_turn_{};
    bool committed_{}, ping_writing_{}, hello_written_{};
    bool power_held_{}, ending_{}, wanted_{}, refused_{};
    std::optional<Time> ready_at_;
    Time deliveries_{};
    std::array<char, 28> accept_{};
    detail::Decoder decoder_;
    std::array<char, text_limit> response_{};
    std::size_t response_size_{}, packet_cap_{}, unsent_{};
    std::size_t fed_{};   // Bytes of the current read that the decoder has taken.
    std::size_t early_{}; // End of the message in it that was delivered ahead of its place.
    bool looked_{};       // look_ahead() has seen the current read.
    bool yielding_{};     // Our cancel is written. Nothing may be held.
    std::array<char, packet_limit> waiting_{};
    std::optional<Bytes> held_; // The refused message, in waiting_.
    Time received_{};
    std::array<char, 125> pong_{};
    std::size_t pong_size_{};
    bool reply_{};
    std::array<char, 4> challenge_{};
    std::array<Item, 7> queue_{};
    std::array<std::array<char, packet_limit>, 3> media_{};
    std::array<std::array<char, text_limit>, 2> controls_{};
    std::array<std::array<char, urgent_limit>, 2> urgent_{};
    Time order_{}, fenced_turn_{}, reply_due_{};
    Kind sending_{};
    std::uint32_t sending_turn_{}, sending_stream_{}, closed_upload_turn_{};
};
} // namespace mikrobi::wss
