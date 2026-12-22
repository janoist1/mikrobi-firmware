#pragma once

#include "mikrobi/wire/streams.hpp"
#include <optional>

namespace mikrobi::session {
using wire::Clock;
using wire::Count;

// Single control owner, one instance per robot for its process lifetime.
// Offline is independent of the local idle/wake monitor. Only a confirmed
// socket can open turns. Its increasing generation names its unique sid,
// including on callbacks where the borrowed wire string is unavailable.
enum class Phase {
    idle,
    queued,
    reserved,
    capture,
    thinking,
    reply,
    buffering,
    playing,
    draining,
    waiting
};
enum class Origin { button, resume };
enum class Detector { model_a, model_b, button };
enum class Next { idle, listen, sleep };
enum class Result { accept, discard, queued, close, retry };
struct Tag {
    Clock generation{};
    Count turn{}, stream{};
    Clock token{};
    // Advances when a turn opens or ends, when a stop meets openers of its own
    // epoch and when a queued start fails. It orders openers and intents, nothing else compares it.
    Clock epoch{};
};
// Outlives Turn. Synchronously mute the tagged output, returning the final
// sample count at silence (at least reported). Bounded and non-reentrant.
struct Speaker {
    virtual ~Speaker() = default;
    virtual Count mute(Tag playback, Count reported) noexcept = 0;
};
struct State {
    Phase phase{};
    bool online{};
    Clock generation{}, token{};
    Count turn{}, upload{}, playback{}, settled{};
    Next next{};
    bool invariant() const noexcept;
};

// Connected.sid is stable until disconnect. All other views expire at step
// return. Peer carries S->D lifecycle events. Packet follows header validation.
// Streams owns sample and packet validation. For media_end, check socket and
// turn first, then call FW-018 Streams::end. Only accept becomes Peer. Pass
// discard and errors through Rejected with the original observation time.
// Every other stream control goes to Peer first and its effect names the call:
// begin and retire (crossed) -> Streams::open, receive -> Streams::packet,
// withdraw -> Streams::close(server) with the detail of the action (CLO-2).
// Feed a fatal status of these calls back as Rejected before any other step.
// A call without a turn keeps session scope even during a live turn. Only
// live turns may authorize correlated calls. Jobs and job acknowledgements
// may refer to retired turns and leave turn state unchanged (SES-4).
// Writer grants ordinary synchronous commits when unblocked. Cancellation
// controls stay outstanding through partial writes. Feed Written in order
// at final-byte completion, with the original action tag and effect.
// Use one monotonic clock. Omit timestamps only for immediate dispatch.
// Dispatch completed writes and observed frames in timestamp order (wire
// order for frames, write before its answer) before other work or timeout.
struct Connected {
    Clock generation{};
    wire::Text sid;
    Count up_ms = 20;
};
struct Disconnected {
    Clock generation{};
};
struct Writer {
    Clock generation{};
    bool blocked{};
};
struct Rejected {
    Tag tag; // Snapshot of the failing stream, never the current tag at delivery.
    wire::Status status{};
    std::optional<Clock> detected_us{};
};
struct Peer {
    Clock generation{};
    const wire::Event &event;
    std::optional<Clock> observed_us{};
};
struct Packet {
    Clock generation{};
    wire::Header header;
    std::optional<Clock> observed_us{};
};
struct Tick {};
// Openers carry tag() as it was when the press, wake or notice was observed.
// One from another connection or epoch is stale and discarded. A button Start
// takes over a resume, which then no longer yields to an older press.
// A stop and an opener that saw the same epoch are ordered by observation time,
// in either order of dispatch. An opener without observed_us counts as the older.
// A wish deferred over an active turn needs a new tag() when it is offered.
struct Start {
    Tag tag; // For resume, the tag of the complete action instead.
    Origin origin = Origin::button;
    std::optional<Clock> observed_us{};
};
struct Wake {
    Tag tag;
    Detector detector{};
    bool greeting{};
    std::optional<Clock> observed_us{};
};
struct Notice {
    Tag tag;
    std::optional<Clock> observed_us{};
};
struct Commit {
    Tag tag;
    bool tail_clear{};
    bool manual{};
    Count pre_samples{};
};
struct Stop {
    Tag tag;
    Count packets{}, samples{};
    bool limit{};
};
enum class Cause { button, superseded, timeout, backpressure, media_gap, shutdown };
// button, superseded and shutdown are intents. They target the turn across its
// phases and streams, also when the tag was taken while its start was queued.
// They reach the automatic resume of that turn too, whether it is still advice,
// queued or committed, and every opener observed before them, dispatched or not.
// timeout, backpressure and media_gap are failures of what the tag names. They
// need that stream (or none) of an open or queued turn to be live still.
// No abort crosses a generation.
struct Abort {
    Tag tag;
    Cause cause{};
    std::optional<Clock> detected_us{};
};
struct Vad {
    Tag tag;
    wire::SpeechProgress hint;
};
struct Upload {
    Tag tag;
    Count slot{};
};
struct Play {
    Tag tag;
    Count slot{};
};
struct Rendered {
    Tag tag;
    Count played{};
};
struct Report {
    Tag tag;
    wire::Playout report;
};
enum class Effect {
    reserve,
    greeting,
    notice,
    open,
    upload,
    hint,
    stop,
    withdraw,
    transcript,
    begin,
    retire,
    receive,
    cue,
    play,
    end,
    report,
    call,
    complete,
    fence,
    speech_lost,
    retry_capture,
    cancel,
    cancelled,
    disconnect,
    close
};
struct Written {
    Tag tag;
    Effect effect{};
    Clock completed_us{};
};
using Input =
    std::variant<Connected, Disconnected, Writer, Written, Rejected, Peer, Packet, Tick, Start,
                 Wake, Notice, Commit, Stop, Abort, Vad, Upload, Play, Rendered, Report>;

using Detail =
    std::variant<std::monostate, Count, wire::WakeEvent, wire::ListenOpen, wire::ListenClose,
                 wire::SpeechProgress, wire::Playout, wire::Error, wire::Cancel, wire::Cancelled>;
struct Action {
    Effect effect{};
    Tag tag;
    Detail detail{};
};
// Consume in order before another step. A slot stays with its pool owner
// until handoff, withdraw (all unsent upload), fence or disconnect (all).
// Peer effects authorize use of the current event only. Retire burns a
// crossed open in Streams without delivering it. Speaker is muted inside the fence.
// On fence, purge, invalidate callbacks and stop owned work before any write.
// Backpressure in an open turn before its upload closed lost speech, from Abort or
// a full writer alike. A start that was only queued ends without either effect.
// speech_lost follows the fence at once, for local feedback even if the writer
// never recovers. retry_capture is the session error on the wire. Send it
// immediately before the cancel in the same control lane. The cancel deadline
// covers both through its last byte.
// Close carries the transport code (zero for immediate abort).
struct Actions {
    Result result = Result::accept;
    static constexpr std::size_t capacity = 11; // Ten live uploads and their close.
    std::array<Action, capacity> items{};
    std::size_t size{};
    void emit(Action action) noexcept;
};

// Legal paths (every other local input returns discard and changes nothing,
// except that Tick and the Writer status of a lost socket are just ignored):
// idle -> queued (button or advised resume) or reserved (wake) -> capture
// only on a clean commit. Greeting and notice go straight to thinking.
// capture -> thinking on committed stop or authoritative close, never VAD.
// thinking -> reply -> buffering -> playing -> draining -> reply. End may
// precede first play. Wire repeats are discarded on retirement (IDS-3).
// A second accepted end for the draining stream violates TRN-4.
// Only committed drain permits another stream. Only fillers may precede the single answer.
// thinking/reply -> idle on turn_end. No capture while output is live. Advice never opens a turn.
// IDs advance only on commit (turn +1, odd up/even down +2), except FEN-5.
// Withdrawing a queued start consumes only its unique capture token.
// Abort fences once -> waiting for our ack, peer-only cancel -> idle.
// Repeats do nothing. Crossed cancels require both answers before reuse.
// A button Start, Wake or Notice while waiting returns retry and changes nothing,
// as do Wake and Notice behind a blocked writer or an unfinished answer.
// Resubmit after settlement and obtain a fresh clean-tail check.
// A valid Commit without a clean tail, or blocked by the writer or an unfinished
// answer, returns retry. Recheck the tail with the same tag after progress.
// An ack before cancel commit is discarded and leaves its write pending.
// After every step arm the owner timer at next_deadline(), even when blocked.
// The local trigger reserves time for wake lag, ready queue and transport abort.
// A matching answer observed from cancel handoff until 1 s after its commit
// settles even on a later poll. Frames count from observation for the local
// deadline as well. An accepted Written leaves the deadline of the other control
// to the armed timer, since its completion may be next in the queue.
class Turn {
  public:
    explicit Turn(Speaker &speaker) noexcept : speaker_(&speaker) {}
    static constexpr Clock local_limit_us = 100'000, ack_limit_us = 1'000'000;
    static constexpr Clock wake_lag_us = 20'000, dispatch_us = 10'000, transport_abort_us = 10'000;
    static constexpr Clock local_margin_us = wake_lag_us + dispatch_us + transport_abort_us;
    static constexpr Clock local_trigger_us = local_limit_us - local_margin_us;
    // Earliest absolute monotonic trigger in microseconds, or none when
    // disarmed. Local time starts at abort receipt, ack time at cancel commit.
    std::optional<Clock> next_deadline() const noexcept;
    const State &state() const noexcept { return state_; }
    // Snapshot when starting work. Preserve unchanged through its callback.
    // Only capture needs a token. Playback IDs are never given back.
    Tag tag() const noexcept;
    Actions step(Clock now, const Input &input) noexcept;

  private:
    enum class Kind { answer, story, greeting, notice };
    struct Current {
        Kind kind{};
        Count up{}, base{}, latest{}, played{};
        bool manual{}, final_text{}, answered{}, peer_cancel{}, peer_done{};
        std::optional<wire::ListenClose> endpoint;
        Phase crossing{};
        bool resumed{}; // Opened by the advice of the turn before, not by the user.
    };
    Speaker *speaker_;
    State state_;
    Current turn_;
    wire::Text sid_;
    struct Control {
        Tag tag;
        Clock trigger;
        std::optional<Clock> published{};
    };
    // Each direction can have one outstanding control for the latest turn.
    std::optional<Control> cancel_write_, answer_write_;
    Clock now_{}, sent_at_{}, written_at_{}, epoch_{};
    bool blocked_{}, awaiting_{};
    Count capacity_{};
    Origin origin_{};
    // Observation of the opener behind the queued start or latest turn. A time of
    // zero means unknown and yields to every stop.
    Clock opener_epoch_{}, opener_us_{}, stopped_us_{};
    std::optional<Clock> spared_{}; // Older epoch whose openers survive if after stopped_us_.
    std::array<Action, Actions::capacity> pending_{};
    std::size_t count_{};
    std::optional<Clock> write_deadline() const noexcept;
    Clock observation(const Input &input) const noexcept;
    void written(const Written &event, Actions &out) noexcept;
    void urgent(Action action, Clock received, Actions &out) noexcept;
    bool active() const noexcept;
    bool output() const noexcept;
    bool matches(Tag key) const noexcept;
    bool targets(const Abort &abort) const noexcept;
    bool fresh(const Tag &seen, std::optional<Clock> observed) const noexcept;
    void interrupt(const Abort &event, Actions &out) noexcept;
    bool owns(Count stream) const noexcept;
    void dispatch(const Input &input, Actions &out) noexcept;
    void rejected(const Rejected &event, Actions &out) noexcept;
    void start(const Input &input, Actions &out) noexcept;
    void commit(const Commit &open, Actions &out) noexcept;
    void local(const Input &input, Actions &out) noexcept;
    void capture(const Input &input, Actions &out) noexcept;
    void playback(const Input &input, Actions &out) noexcept;
    void report(const Report &event, Actions &out) noexcept;
    void write(Action action, Actions &out) noexcept;
    void publish(Action action, Actions &out) noexcept;
    void fence(Actions &out) noexcept;
    void cancel(wire::Text reason, Clock detected, Actions &out) noexcept;
    void disconnect(Actions &out, int code) noexcept;
    void fatal(Actions &out) noexcept;
    void peer(const Peer &message, Actions &out) noexcept;
    void acknowledge(Count stream, Clock received, Actions &out) noexcept;
    void control(const wire::Event &event, Actions &out) noexcept;
    void endpoint(Count stream, wire::ListenClose close, Actions &out) noexcept;
    void begin(Count stream, wire::Text role, Actions &out) noexcept;
    void finish(const wire::TurnEnd &end, Actions &out) noexcept;
    void retired(const wire::Event &event, Actions &out) noexcept;
    wire::Text role() const noexcept;
    bool reply(wire::Text kind) noexcept;
};
} // namespace mikrobi::session
