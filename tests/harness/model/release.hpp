#ifndef MIKROBI_HARNESS_MODEL_RELEASE_HPP
#define MIKROBI_HARNESS_MODEL_RELEASE_HPP

#include "runner.hpp"

namespace harness {

// R1: compatible offers above last and >= high only. Same selection binds the same
// artifact and retains attempts. Withdraw before selection only. Outcomes are durable.
// R2: maintenance + recovery allow staging to the inactive slot. Only exact size,
// digest and compatibility verify. Timeout and reset each spend a download try (limit 3).
// R3: quiescent + rollback allow exactly one selection. Persist selected before
// requesting the slot. Never disturb the confirmed slot or assets.
// R4: local health through 30000 ms marks valid before persisting confirmed. Reset
// on either side of that boundary must decide differently. Server loss is irrelevant.
enum class Update {
    offer,
    replace,
    withdraw,
    download,
    unsafe,
    finish,
    stall,
    artifact_error,
    select,
    busy,
    reset,
    boot_candidate,
    boot_previous,
    mark_valid,
    healthy,
    timeout,
    fail,
    server_down,
    count
};
// Keep the vector action intact. Supply local manifest and byte checks separately.
// A cut after persist leaves selected durable with the old slot still requested.
// The next reset boots that slot and must conclude rolled-back without a retry.
enum class CheckResult { good, installed, incompatible, bad };
struct Request {
    Update action{};
    unsigned selection = 0;
    unsigned elapsed_ms = 30000;
    CheckResult check = CheckResult::good;
    bool cut_after_persist = false;
};
enum class Stage { idle, offered, downloading, verified, selected, pending_boot };
enum class Outcome { none, confirmed, rolled_back, failed };
constexpr unsigned selected_mark = 4; // Durable R3 phase, distinct from terminal outcomes.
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

std::ostream &operator<<(std::ostream &out, const Request &event);
std::ostream &operator<<(std::ostream &out, const ReleaseState &state);

struct ReleaseDevice;
struct Release {
    using Subject = ReleaseDevice;
    ReleaseState state;
    Request generate(Draws &random) const;
    ReleaseState step(const Request &event, Port &port);
    void conclude(Outcome outcome, Port &port);
    void boot(Update action, Port &port);
};

template <class Check> bool follow_up(Request, Check) { return true; }
} // namespace harness
#endif
