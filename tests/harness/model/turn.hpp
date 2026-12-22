#ifndef MIKROBI_HARNESS_MODEL_TURN_HPP
#define MIKROBI_HARNESS_MODEL_TURN_HPP

#include "runner.hpp"

namespace harness {

// One open socket, ordinary half-duplex replies. Events are local intents or already
// validated peer events, not wire bytes. A disabled local action has no effect.
// IDS-1/2, TRN-2: reserve locally, spend turn and odd upload IDs only on commit.
// TRN-3/4: close before reply, drain every even filler before one answer.
// FEN-1..6: fence before cancel/ack, settle both directions, answer once. Callbacks
// require sid, turn, stream and (for capture) the never reused local token.
// FEN-8: ack timeout closes. A closed socket stays silent until a new session.
enum class Action {
    start,
    commit,
    close_input,
    reply,
    filler,
    answer,
    end_media,
    drain,
    finish,
    abort,
    blocked_abort, // FEN-7/8: writer still unavailable at the 100 ms deadline.
    peer_cancel,
    ack,
    timeout, // No ack 1 s after a written cancel.
    callback,
    pump,
    reconnect, // Fresh negotiated socket after closure.
    count
};
struct Input {
    Action action{};
    unsigned sid = 1, turn = 0, stream = 0, token = 0;
};
enum class Phase { idle, queued, capture, thinking, reply, playing, draining, waiting, closed };
struct TurnState {
    Phase phase = Phase::idle;
    unsigned turn = 0, playback = 0, token = 0;
    unsigned sid = 1;
    bool answered = false, acknowledged = false;
    bool operator==(const TurnState &other) const;
    bool invariant() const;
};

struct TurnDevice;
struct Turn {
    using Subject = TurnDevice;
    TurnState state;
    Input generate(Draws &random) const;
    TurnState step(const Input &event, Port &port);
    Phase crossed = Phase::idle;
    unsigned last_accepted = 0;
    void cancel(Action action, Port &port);
    void advance(Action action);
    void crossing(Action action, Port &port);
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
