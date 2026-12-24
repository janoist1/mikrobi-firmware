#include <doctest.h>

#include "fake_slots.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::update;

namespace {
constexpr auto ordinary = Cause::ordinary, restarted = Cause::restarted, crashed = Cause::crashed;
using S = SlotState;

// A journal whose candidate is image 2 in slot 1.
Journal at(Phase phase) {
    Journal journal;
    journal.phase = phase;
    journal.high = 4;
    journal.last = 3;
    journal.slot = 1;
    journal.app = name_of(2);
    return journal;
}
} // namespace

TEST_CASE("the start decides from reset, slots and records alone") {
    const struct {
        const char *name;
        Cause cause;
        std::uint8_t running;
        S own, other;
        std::uint8_t app;
        Phase phase;
        Role role;
        bool took_over, hold, hold_unless_stored;
        Phase then;
        Outcome outcome;
    } table[] = {
        // Without an update. The first three are what the firmware did before.
        {"normal start", ordinary, 0, S::valid, S::valid, 1, Phase::idle, Role::confirmed, false,
         false, false, Phase::idle, Outcome::none},
        {"own crash", crashed, 0, S::valid, S::valid, 1, Phase::idle, Role::confirmed, false, true,
         true, Phase::idle, Outcome::none},
        {"own restart after a hanging stop", restarted, 0, S::valid, S::valid, 1, Phase::idle,
         Role::confirmed, false, true, true, Phase::idle, Outcome::none},
        {"cable trial", ordinary, 1, S::pending, S::valid, 2, Phase::idle, Role::cable_trial, false,
         false, false, Phase::idle, Outcome::none},
        {"no boot selection", ordinary, 0, S::none, S::none, 1, Phase::idle, Role::unmanaged, false,
         false, false, Phase::idle, Outcome::none},
        {"no boot selection, crash", crashed, 0, S::none, S::none, 1, Phase::idle, Role::unmanaged,
         false, true, true, Phase::idle, Outcome::none},
        {"a bootloader without rollback", crashed, 1, S::fresh, S::valid, 2, Phase::idle,
         Role::unmanaged, false, true, true, Phase::idle, Outcome::none},
        // The new image.
        {"first start of the update, by its own restart", restarted, 1, S::pending, S::valid, 2,
         Phase::selected, Role::update_trial, false, false, false, Phase::pending_boot,
         Outcome::none},
        {"first start of the update, by a power cut", ordinary, 1, S::pending, S::valid, 2,
         Phase::selected, Role::update_trial, false, false, false, Phase::pending_boot,
         Outcome::none},
        {"another image on trial in that slot", ordinary, 1, S::pending, S::valid, 7,
         Phase::selected, Role::cable_trial, false, false, false, Phase::idle,
         Outcome::rolled_back},
        {"a second start of one trial", crashed, 1, S::pending, S::valid, 2, Phase::pending_boot,
         Role::cable_trial, false, true, true, Phase::idle, Outcome::rolled_back},
        {"power cut between mark and record", ordinary, 1, S::valid, S::valid, 2,
         Phase::pending_boot, Role::confirmed, false, false, false, Phase::idle,
         Outcome::confirmed},
        {"crash between mark and record", crashed, 1, S::valid, S::valid, 2, Phase::pending_boot,
         Role::confirmed, false, true, true, Phase::idle, Outcome::confirmed},
        // The previous image, which is a Mikrobi too.
        {"the update crashed", crashed, 0, S::valid, S::aborted, 1, Phase::pending_boot,
         Role::confirmed, true, false, true, Phase::idle, Outcome::rolled_back},
        {"the update died before it wrote anything", crashed, 0, S::valid, S::aborted, 1,
         Phase::selected, Role::confirmed, true, false, true, Phase::idle, Outcome::rolled_back},
        {"power cut during the trial", ordinary, 0, S::valid, S::aborted, 1, Phase::pending_boot,
         Role::confirmed, true, false, false, Phase::idle, Outcome::rolled_back},
        {"the update gave up", restarted, 0, S::valid, S::invalid, 1, Phase::pending_boot,
         Role::confirmed, true, false, false, Phase::idle, Outcome::rolled_back},
        {"power cut between record and selection", ordinary, 0, S::valid, S::none, 1,
         Phase::selected, Role::confirmed, true, false, false, Phase::idle, Outcome::rolled_back},
        {"sent back by hand", restarted, 0, S::valid, S::invalid, 1, Phase::idle, Role::confirmed,
         true, false, false, Phase::idle, Outcome::none},
        // Later, the same slots look the same, but the crash is its own.
        {"own crash after an update that failed", crashed, 0, S::valid, S::aborted, 1, Phase::idle,
         Role::confirmed, false, true, true, Phase::idle, Outcome::none},
        {"own crash after a way back", crashed, 0, S::valid, S::invalid, 1, Phase::idle,
         Role::confirmed, false, true, true, Phase::idle, Outcome::none},
        // A download.
        {"power cut during a download", ordinary, 0, S::valid, S::none, 1, Phase::downloading,
         Role::confirmed, false, false, false, Phase::offered, Outcome::none},
        {"crash during a download", crashed, 0, S::valid, S::none, 1, Phase::downloading,
         Role::confirmed, false, true, true, Phase::offered, Outcome::none},
        {"a verified download waits", ordinary, 0, S::valid, S::none, 1, Phase::verified,
         Role::confirmed, false, false, false, Phase::verified, Outcome::none},
    };
    for (const auto &row : table) {
        CAPTURE(row.name);
        SlotView view;
        view.running = row.running;
        view.state[row.running] = row.own;
        view.state[1U - row.running] = row.other;
        const auto got = judge(row.cause, view, name_of(row.app), at(row.phase));
        CHECK(got.role == row.role);
        CHECK(got.took_over == row.took_over);
        CHECK(got.hold == row.hold);
        CHECK(got.hold_unless_stored == row.hold_unless_stored);
        CHECK(got.journal.phase == row.then);
        CHECK(got.journal.outcome == row.outcome);
        CHECK(got.news == (row.phase != row.then));
        CHECK((got.journal.last == 4) == (row.outcome != Outcome::none));
    }
}

TEST_CASE("the takeover excuses one crash only, and none without a record") {
    for (const bool full : {false, true}) {
        CAPTURE(full);
        Supply supply;
        PoweredRecords records(supply);
        SlotView view{0, {S::valid, S::aborted}, false};
        Ledger ledger(records, true);
        ledger.load();
        ledger.journal = at(Phase::pending_boot);
        REQUIRE(ledger.save());
        records.full = full;
        CHECK(settle(Cause::crashed, view, name_of(1), ledger).hold == full);

        Ledger next(records, true);
        next.load();
        CHECK(settle(Cause::crashed, view, name_of(1), next).hold);
    }
}

TEST_CASE("without kept records an update cannot be told from a cable trial") {
    Supply supply;
    PoweredRecords records(supply);
    Ledger written(records, true);
    written.load();
    written.journal = at(Phase::selected);
    REQUIRE(written.save());
    const SlotView view{1, {S::valid, S::pending}, true};
    for (const bool kept : {true, false}) {
        CAPTURE(kept);
        const int writes = records.writes;
        Ledger ledger(records, kept);
        ledger.load();
        const auto boot = settle(Cause::restarted, view, name_of(2), ledger);
        CHECK(boot.role == (kept ? Role::update_trial : Role::cable_trial));
        CHECK_FALSE(boot.hold);
        CHECK(records.writes == writes + (kept ? 1 : 0));
    }
    records.broken = true;
    Ledger broken(records, true);
    broken.load();
    CHECK(settle(Cause::restarted, view, name_of(2), broken).role == Role::cable_trial);
}

TEST_CASE("the start log names every role differently") {
    const std::string names[] = {text(Role::confirmed), text(Role::update_trial),
                                 text(Role::cable_trial), text(Role::unmanaged)};
    for (std::size_t i = 0; i < 4; ++i) {
        for (std::size_t j = 0; j < i; ++j) {
            CHECK(names[i] != names[j]);
        }
    }
    CHECK(names[2].find("never confirms") != std::string::npos);
}
