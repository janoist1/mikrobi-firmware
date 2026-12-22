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
    boundary,
    expire,
    callback,
    pump,
    count
};
enum class Connection { closed, negotiating, ready, active, cancelling };
enum class Context { fresh, resumed, expired };
struct ResumeState {
    Connection phase = Connection::closed;
    Context context = Context::fresh;
    unsigned sid = 0, settled = 0;
    bool operator==(const ResumeState &other) const;
    bool invariant() const;
};

struct ResumeDevice;
struct Resume {
    using Subject = ResumeDevice;
    ResumeState state;
    unsigned issued = 0, age_ms = 0;
    Link generate(Draws &random) const;
    ResumeState step(Link event, Port &port);
};

template <class Check> bool follow_up(Link event, Check check) {
    return (event != Link::cancel && event != Link::loss) ||
           (check(Link::pump) && check(Link::callback) && check(Link::pump));
}
} // namespace harness
#endif
