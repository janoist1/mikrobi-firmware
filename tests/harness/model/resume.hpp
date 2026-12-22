#ifndef MIKROBI_HARNESS_MODEL_RESUME_HPP
#define MIKROBI_HARNESS_MODEL_RESUME_HPP

#include "runner.hpp"

namespace harness {

// SES-1..3 and RES-1..4. Loss fences live work, including a cancel awaiting ack.
// Hello offers only the last settled turn. A lost ack leaves that offer intact.
// The synthetic server selects context through 60000 ms in scope, expired outside
// it, fresh without negotiation. Every accepted ack starts empty in a new sid.
// An old callback cannot produce effects even when turn and stream IDs match.
enum class Link {
    connect,
    accept,
    fresh,
    foreign,
    lose_ack,
    open,
    finish,
    cancel,
    ack,
    loss,
    tick,     // 1 ms
    almost,   // 999 ms
    deadline, // 1000 ms
    boundary,
    expire,
    callback,
    pump,
    count
};
enum class Connection { closed, negotiating, ready, active, cancelling };
enum class Context { fresh, resumed, expired };
// NEG-5 at the lifecycle boundary, after profile negotiation. Never
// accept the offered sid. Fresh iff no resume record was offered and
// selected together. Failure closes 1002 with no session established.
struct HelloAck {
    unsigned offered = 0, sid = 0;
    bool selected = false;
    Context context = Context::fresh;
};
struct ResumeState {
    Connection phase = Connection::closed;
    Context context = Context::fresh;
    unsigned sid = 0, settled = 0;
    bool operator==(const ResumeState &other) const;
    bool invariant() const;
};

std::ostream &operator<<(std::ostream &out, Link event);
std::ostream &operator<<(std::ostream &out, const ResumeState &state);

// FEN-3/8: an unsolicited ack fences and closes. A written cancel must
// settle before 1000 ms. Charge any remaining clock advance to RES-1.
unsigned advance_ms(Link event);
struct ResumeDevice;
struct Resume {
    using Subject = ResumeDevice;
    ResumeState state;
    unsigned issued = 0, wait_ms = 0;
    std::uint64_t age_ms = 0;
    Link generate(Draws &random) const;
    ResumeState step(HelloAck ack, Port &port);
    ResumeState step(Link event, Port &port);
};

template <class Check> bool follow_up(Link event, Check check) {
    return (event != Link::cancel && event != Link::loss) ||
           (check(Link::pump) && check(Link::callback) && check(Link::pump));
}
} // namespace harness
#endif
