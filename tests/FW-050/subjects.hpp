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
    refund
};

struct TurnDevice {
    Fault fault = Fault::none;
    TurnState view{};
    Phase retired = Phase::idle;
    unsigned latest = 0, delay = 0;
    TurnState step(const Input &e, Port &port);
    void control(Action action, Port &port);
    void stop(bool local, Port &port);
    void dispatch(const Input &e, Port &port);
    void advance(Action event, Phase &remote);
};

struct ResumeDevice {
    Fault fault = Fault::none;
    ResumeState view{};
    unsigned socket = 0;
    std::uint64_t clock = 0, ended = 0;
    ResumeState step(Link event, Port &port);
};

// Alternative composition. Derive settlement from the turn owner on each step.
// No stored ResumeState or separate turn counter.
struct ComposedDevice {
    TurnDevice owner;
    unsigned sid = 0, issued = 0, elapsed = 0;
    bool online = false, connecting = false;
    Context context = Context::fresh;
    ResumeState step(Link event, Port &port);
    void route(Link event, Port &port);
    ResumeState snapshot() const;
};

struct ReleaseDevice {
    Fault fault = Fault::none;
    ReleaseState view{};
    ReleaseState step(Request e, Port &port);
    void decide(Outcome result, Port &port);
    void trial(Update action, Port &port);
};

} // namespace harness
#endif
