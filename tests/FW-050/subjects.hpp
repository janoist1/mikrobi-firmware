#ifndef MIKROBI_FW050_SUBJECTS_HPP
#define MIKROBI_FW050_SUBJECTS_HPP

#include "model/release.hpp"
#include "model/resume.hpp"
#include "model/turn.hpp"

namespace harness {

// Test subjects own their state. They never consult the oracle or its generator.
enum class Fault {
    none,
    skip_fence,
    stale_stream,
    late_write,
    duplicate_ack,
    replay,
    keep_trial,
    retry_selection,
    refund,
    upload_closed,
    old_token,
    ignore_ids,
    ignore_ack,
    late_deadline,
    select_first,
    free_timeout,
    crossed_role,
    crossed_twice,
    unchecked_cancel,
    keep_queue,
    upload_after_queued_close,
    older_playback
};

struct TurnDevice {
    Fault fault = Fault::none;
    TurnState view{};
    Phase retired = Phase::idle;
    Kind kind = Kind::answer;
    bool answered = false, acknowledged = false;
    unsigned latest = 0, delay = 0, up = 0, base = 0, played = 0;
    bool settled = false, endpoint = false, blocked = false;
    Turn::Result result = Turn::Result::accept;
    std::vector<Attempt> queue{};
    void write(Attempt a, Port &port);
    void flush(Port &port);
    TurnState step(const Input &e, Port &port);
    void dispatch(const Input &e, Port &port);
    void stop(bool local, Port &port);
    void fail(Port &port);
    void control(const Input &e, Port &port);
    void open(Action action, Port &port);
};

// A second implementation keeps the live transaction apart from the session
// ledger. A local cancel moves the transaction into a crossing window.
struct LedgerTurn {
    struct Transaction {
        Phase phase = Phase::idle;
        Kind role = Kind::answer;
        unsigned up = 0, first = 0, last = 0;
        bool final = false, ended = false, endpoint = false;
        unsigned played = 0;
    } tx;
    unsigned session = 1, turn = 0, uploads = 0, down = 0, cookie = 0;
    bool closed = false, queued = false, waiting = false, replied = false;
    TurnState step(const Input &e, Port &port);
    Turn::Result result = Turn::Result::accept;
    bool paused = false;
    std::vector<Attempt> outbox;
    void emit(Attempt item, Port &port);
    TurnState snapshot() const;
    bool peer(const Input &e, Port &port);
    bool transition(const Input &e);
    void local(const Input &e, Port &port);
};

struct ResumeDevice {
    Fault fault = Fault::none;
    ResumeState view{};
    unsigned socket = 0;
    std::uint64_t deadline = 0;
    std::uint64_t clock = 0, ended = 0;
    ResumeState step(HelloAck ack, Port &port);
    ResumeState step(Link event, Port &port);
};

// Alternative composition. Derive settlement from the turn owner on each step.
// No stored ResumeState or separate turn counter.
struct ComposedDevice {
    TurnDevice owner;
    unsigned sid = 0, issued = 0, elapsed = 0, remaining = 0;
    bool online = false, connecting = false;
    Context context = Context::fresh;
    ResumeState step(HelloAck ack, Port &port);
    ResumeState step(Link event, Port &port);
    void route(Link event, Port &port);
    ResumeState snapshot() const;
};

struct ReleaseDevice {
    Fault fault = Fault::none;
    ReleaseState view{};
    ReleaseState step(const Request &e, Port &port);
    void decide(Outcome result, Port &port);
    void trial(Update action, Port &port);
};

// Boot journal and physical selector are independent.
struct Slots {
    Stage journal = Stage::idle;
    Outcome result = Outcome::none;
    std::int64_t seen = -1, concluded = -1;
    unsigned tries = 0, old = 0, selector = 0;
    bool marked = false;
    ReleaseState step(const Request &e, Port &port);
    void complete(Outcome outcome, Port &port);
};

} // namespace harness
#endif
