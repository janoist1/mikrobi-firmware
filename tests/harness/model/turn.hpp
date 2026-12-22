#ifndef MIKROBI_HARNESS_MODEL_TURN_HPP
#define MIKROBI_HARNESS_MODEL_TURN_HPP

#include "runner.hpp"

namespace harness {

// TRN-1/2: start queues a local open. Only commit spends the next odd upload ID
// and, unless already reserved, the next turn. Greeting and notice skip capture.
// TRN-3/4/5: peer controls require the live sid, turn, role and stream where
// present. A foreign sid on the live socket is fatal (ENV-4). Late input
// from a closed socket never reaches this machine (SES-3). Callbacks can.
// Retired controls are discarded except for FEN-2/3/5. A peer end, cancel
// or acknowledgement closes its crossing window. Check duplicate cancel
// before stream ownership. A stream stays live through the drain.
// Until unblock, queued media, close and drain cannot move the peer's
// phase. An endpoint withdraws waiting uploads, a fence all waiting output.
// CLO-1/2 and HDX-1: after either close no upload callback can reach the writer.
// FEN-1..8: fence before cancel/ack. A callback needs every ID plus the unique
// local capture token for uploads. No open until both cancels settle.
enum class Action {
    start,
    commit,
    reserve,
    greeting,
    notify,
    close_input,
    drain,
    abort,
    blocked_abort,
    timeout,
    callback,
    pump,
    reconnect,
    peer_close,
    reply,
    filler,
    answer,
    end_media,
    finish,
    peer_cancel,
    ack,
    count,
    // Scripted wire replay also exercises blocked commits and playout reports.
    block,
    unblock,
    packet,
    progress,
    call,
    cue,
    goodbye
};
enum class Kind { answer, greeting, notice, story };
enum class End { failed, ok, busy, empty, expired };
enum class Next { idle, listen, sleep };
struct Input {
    Action action{};
    unsigned sid = 1, turn = 0, stream = 0, token = 0;
    Kind kind = Kind::answer;
    unsigned played = 0;
    End end = End::failed;
    Next next = Next::idle;
    bool expressions = false, identifier = false;
};
enum class Phase {
    idle,
    queued,
    reserved,
    capture,
    thinking,
    reply,
    playing,
    draining,
    waiting,
    closed
};
struct TurnState {
    Phase phase = Phase::idle;
    unsigned turn = 0, playback = 0, token = 0, sid = 1, upload = 0;
    bool operator==(const TurnState &other) const;
    bool invariant() const;
};

std::ostream &operator<<(std::ostream &out, const Input &event);
std::ostream &operator<<(std::ostream &out, const TurnState &state);

struct TurnDevice;
struct Turn {
    using Subject = TurnDevice;
    TurnState state;
    Input generate(Draws &random) const;
    TurnState step(const Input &event, Port &port);
    // FEN-5 can consume a stream ID on a discard. Keep disposition separate.
    enum class Result { accept, discard, close, queued };
    Result result = Result::accept;

  private:
    Phase crossed = Phase::idle;
    Kind kind = Kind::answer;
    unsigned current_up = 0, before_down = 0, latest = 0, played = 0;
    bool answered = false, acknowledged = false, blocked = false;
    bool peer_done = false, endpoint = false;
    Input crossing(Draws &random) const;
    Input writer(Draws &random) const;
    std::vector<Attempt> pending;
    void send(Attempt attempt, Port &port);
    void fence(Port &port);
    void fatal(Port &port);
    void begin(Action action, Port &port);
    void local(const Input &event, Port &port);
    void control(const Input &event, Port &port);
    void retired(const Input &event, Port &port);
    void active(const Input &event, Port &port);
};

template <class Check> bool follow_up(Input event, Check check) {
    if (event.action != Action::abort && event.action != Action::peer_cancel &&
        event.action != Action::blocked_abort) {
        return true;
    }
    event.action = Action::callback;
    return check(Input{Action::pump}) && check(event) && check(Input{Action::pump});
}
} // namespace harness
#endif
