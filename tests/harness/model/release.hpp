#ifndef MIKROBI_HARNESS_MODEL_RELEASE_HPP
#define MIKROBI_HARNESS_MODEL_RELEASE_HPP

#include "runner.hpp"

namespace harness {

// R1: compatible offers above last and >= high only. Same selection binds the same
// artifact and retains attempts. Withdraw before selection only. Outcomes are durable.
// R2: maintenance + recovery allow staging to the inactive slot. Only exact size,
// digest and compatibility verify. A reset during download spends one of three tries.
// R3: quiescent + rollback allow exactly one selection. Reset in selected models
// candidate boot, previous models fallback. Never disturb the confirmed slot or assets.
// R4: local health through 30000 ms marks valid before persisting confirmed. Reset
// on either side of that boundary must decide differently. Server loss is irrelevant.
enum class Update {
    offer,
    installed,
    incompatible,
    withdraw,
    download,
    unsafe,
    verified,
    bad,
    select,
    busy,
    reset,
    previous,
    mark_valid,
    healthy,
    timeout,
    failure,
    offline,
    count
};
struct Request {
    Update action{};
    unsigned selection = 0;
    unsigned elapsed_ms = 30000;
};
enum class Stage { idle, offered, downloading, verified, selected, pending_boot };
enum class Outcome { none, confirmed, rolled_back, failed };
struct ReleaseState {
    Stage phase = Stage::idle;
    Outcome outcome = Outcome::none;
    std::int64_t high = -1, last = -1; // Zero is a valid uint32 selection.
    unsigned attempts = 0;
    unsigned confirmed = 0, running = 0, selected = 0;
    bool valid = false;
    bool operator==(const ReleaseState &other) const;
    bool invariant() const;
};

struct ReleaseDevice;
struct Release {
    using Subject = ReleaseDevice;
    ReleaseState state;
    Request generate(Draws &random) const;
    ReleaseState step(Request event, Port &port);
    void conclude(Outcome outcome, Port &port);
    void boot(Update action, Port &port);
};

template <class Check> bool follow_up(Request, Check) { return true; }
} // namespace harness
#endif
