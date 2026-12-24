#include "mikrobi/update/boot.hpp"

namespace mikrobi::update {

const char *text(Role role) noexcept {
    switch (role) {
    case Role::confirmed:
        return "confirmed";
    case Role::update_trial:
        return "update on trial, confirms itself when healthy";
    case Role::cable_trial:
        return "cable trial, never confirms itself";
    case Role::unmanaged:
        break;
    }
    return "not in the boot selection, never confirms itself";
}

namespace {
Role role_of(SlotState own) noexcept {
    return own == SlotState::valid     ? Role::confirmed
           : own == SlotState::pending ? Role::cable_trial
                                       : Role::unmanaged;
}
} // namespace

Verdict judge(Cause cause, const SlotView &slots, const Digest &app,
              const Journal &journal) noexcept {
    Verdict result;
    result.journal = journal;
    result.news = true;
    auto &next = result.journal;
    const auto own = slots.own();
    result.role = role_of(own);
    // The bootloader starts a trial once, so a trial never ended the run before it.
    bool excused = own == SlotState::pending;
    bool excused_if_stored = false;

    if (journal.phase == Phase::downloading) {
        next.failed(); // The restart ended it.
    } else if (journal.phase < Phase::selected) {
        result.news = false;
    } else if (journal.slot != slots.running) {
        next.conclude(Outcome::rolled_back);
        result.took_over = excused_if_stored = true;
    } else if (journal.app != app) {
        next.conclude(Outcome::rolled_back); // Somebody has put another image there.
    } else if (own == SlotState::valid) {
        next.conclude(Outcome::confirmed); // The power went between the mark and the record.
    } else if (own == SlotState::pending && journal.phase == Phase::selected) {
        next.booted();
        result.role = Role::update_trial;
    } else {
        // A second start of one trial. The bootloader should have prevented it.
        next.conclude(Outcome::rolled_back);
        excused = false;
    }
    // Only an image that rejected itself leaves this state, and then it restarts.
    if (cause == Cause::restarted && slots.other() == SlotState::invalid) {
        result.took_over = excused = true;
    }
    const bool ended_itself = cause != Cause::ordinary;
    result.hold = ended_itself && !excused && !excused_if_stored;
    result.hold_unless_stored = ended_itself && !excused;
    return result;
}

Boot settle(Cause cause, const SlotView &slots, const Digest &app, Ledger &ledger) noexcept {
    const auto verdict = judge(cause, slots, app, ledger.journal);
    bool stored = true;
    if (verdict.news) {
        ledger.journal = verdict.journal;
        stored = ledger.save();
    }
    return {verdict.role, verdict.took_over, stored ? verdict.hold : verdict.hold_unless_stored};
}

} // namespace mikrobi::update
