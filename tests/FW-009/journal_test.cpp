#include <doctest.h>

#include <fstream>

#include "fake_slots.hpp"
#include "model/release.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using harness::Effect;
using harness::ReleaseState;
using harness::Stage;
using update::Journal;
using update::Ledger;
using update::Outcome;
using update::Phase;

namespace {
// The journal behind the frozen server model. The slots are two numbers, and each start goes
// through the real decision.
struct JournalDevice {
    Supply supply;
    PoweredRecords records{supply};
    Ledger ledger{records, true};
    unsigned confirmed = 0, running = 0, selected = 0;
    bool valid = false;

    JournalDevice() { ledger.load(); }
    JournalDevice(const JournalDevice &) = delete;

    void persist(harness::Port &port, unsigned detail) {
        REQUIRE(ledger.save());
        port({Effect::persist, static_cast<unsigned>(ledger.journal.high), detail});
    }
    void conclude(Outcome outcome, harness::Port &port) {
        ledger.journal.conclude(outcome);
        ended(port);
    }
    void ended(harness::Port &port) {
        const auto outcome = ledger.journal.outcome;
        if (outcome == Outcome::confirmed) {
            confirmed = running;
        }
        running = selected = confirmed;
        valid = false;
        persist(port, static_cast<unsigned>(outcome));
    }
    void start(harness::Port &port) {
        update::SlotView view;
        view.running = static_cast<std::uint8_t>(running);
        view.state[confirmed] = SlotState::valid;
        if (running != confirmed) {
            view.state[running] = valid ? SlotState::valid : SlotState::pending;
        } else {
            view.state[1 - running] = SlotState::aborted;
        }
        ledger.load(); // Nothing else survives.
        const auto before = ledger.journal.last;
        settle(update::Cause::ordinary, view, name_of(running == confirmed ? 1 : 2), ledger);
        if (ledger.journal.last != before) {
            ended(port);
        }
    }

    ReleaseState step(const harness::Request &event, harness::Port &port) {
        using U = harness::Update;
        auto &journal = ledger.journal;
        const bool trial = journal.phase == Phase::pending_boot;
        const bool late = event.elapsed_ms > 30000;
        switch (event.action) {
        case U::offer: {
            const update::Artifact same{1, {}};
            const bool counts = journal.phase == Phase::idle && journal.open(event.selection);
            journal.offer(event.selection, same, event.check != harness::CheckResult::incompatible);
            if (counts && event.check == harness::CheckResult::installed) {
                conclude(Outcome::confirmed, port);
            }
            break;
        }
        case U::withdraw:
        case U::replace:
            journal.withdraw();
            break;
        case U::download:
            if (journal.phase == Phase::offered) {
                port({Effect::stage, 1 - confirmed});
            }
            journal.download(static_cast<std::uint8_t>(1 - confirmed));
            break;
        case U::finish:
            if (event.check == harness::CheckResult::good) {
                journal.downloaded(name_of(2));
                break;
            }
            [[fallthrough]];
        case U::stall:
        case U::artifact_error:
            fail(port);
            break;
        case U::select:
            if (journal.phase == Phase::verified) {
                journal.select();
                persist(port, harness::selected_mark);
                if (!event.cut_after_persist) {
                    selected = 1 - confirmed;
                    port({Effect::select, selected});
                }
            }
            break;
        case U::boot_previous:
            if (journal.phase >= Phase::selected) {
                running = confirmed;
                start(port);
            }
            break;
        case U::boot_candidate:
        case U::reset:
            if (event.action == U::boot_candidate &&
                (journal.phase < Phase::selected || selected == confirmed)) {
                break;
            }
            if (trial) {
                running = valid ? selected : confirmed; // The bootloader.
            } else if (journal.phase == Phase::selected) {
                running = selected;
            }
            start(port);
            break;
        case U::mark_valid:
        case U::healthy:
            if (!trial) {
                break;
            }
            if (late) {
                conclude(valid ? Outcome::confirmed : Outcome::rolled_back, port);
                break;
            }
            if (!valid) {
                port({Effect::valid, running});
            }
            valid = true;
            if (event.action == U::healthy) {
                conclude(Outcome::confirmed, port);
            }
            break;
        case U::timeout:
        case U::fail:
            if (trial) {
                conclude(valid ? Outcome::confirmed : Outcome::rolled_back, port);
            } else if (event.action == U::timeout) {
                fail(port);
            }
            break;
        default:
            break;
        }
        return view();
    }
    void fail(harness::Port &port) {
        if (ledger.journal.phase == Phase::downloading) {
            const auto before = ledger.journal.last;
            ledger.journal.failed();
            if (ledger.journal.last != before) {
                ended(port);
            }
        }
    }
    ReleaseState view() {
        REQUIRE(ledger.save());
        const auto &journal = ledger.journal;
        return {static_cast<Stage>(journal.phase),
                static_cast<harness::Outcome>(journal.outcome),
                journal.high,
                journal.last,
                journal.attempts,
                confirmed,
                running,
                selected,
                valid};
    }
};
} // namespace

TEST_CASE("the journal follows the frozen server model in any order of events") {
    for (unsigned seed = 1; seed <= 200; ++seed) {
        CAPTURE(seed);
        harness::run_model<harness::Release, JournalDevice>(seed, 200);
    }
}

TEST_CASE("the journal follows every pinned vector of services v1.0") {
    using U = harness::Update;
    using Check = harness::CheckResult;
    const std::map<std::string, U> events{{"offer", U::offer},
                                          {"download", U::download},
                                          {"finish", U::finish},
                                          {"stall", U::stall},
                                          {"artifact-error", U::artifact_error},
                                          {"withdraw", U::withdraw},
                                          {"replace", U::replace},
                                          {"reset", U::reset},
                                          {"boot-candidate", U::boot_candidate},
                                          {"boot-previous", U::boot_previous},
                                          {"mark-valid", U::mark_valid},
                                          {"select", U::select},
                                          {"fail", U::fail},
                                          {"server-down", U::server_down},
                                          {"healthy", U::healthy},
                                          {"timeout", U::timeout}};
    const std::map<std::string, Check> checks{{"good", Check::good},
                                              {"bad", Check::bad},
                                              {"incompatible", Check::incompatible},
                                              {"installed", Check::installed}};
    const std::vector<std::string> phases{"idle",     "offered",  "downloading",
                                          "verified", "selected", "pending-boot"};
    const std::vector<std::string> outcomes{"none", "confirmed", "rolled-back", "failed"};
    std::ifstream input(RELEASE_VECTORS);
    std::string name, previous, action, check, phase, outcome;
    unsigned selection = 0, elapsed = 0, running = 0, selected = 0, count = 0;
    int last = 0, attempts = 0;
    std::optional<JournalDevice> device;
    harness::Port port;
    while (input >> name >> action >> check >> selection >> elapsed >> phase >> running >>
           selected >> last >> attempts >> outcome) {
        CAPTURE(name);
        CAPTURE(action);
        ++count;
        if (previous != name) {
            device.emplace();
            previous = name;
        }
        const auto got =
            device->step({events.at(action), selection, elapsed, checks.at(check)}, port);
        CHECK(phases[static_cast<std::size_t>(got.phase)] == phase);
        CHECK(got.running == running);
        CHECK(got.selected == selected);
        CHECK((last == -2 || got.last == last));
        CHECK((attempts == -1 || got.attempts == static_cast<unsigned>(attempts)));
        CHECK((outcome == "-" || outcomes[static_cast<std::size_t>(got.outcome)] == outcome));
    }
    CHECK(count == 114);
}

TEST_CASE("a journal comes back whole or not at all") {
    Supply supply;
    PoweredRecords records(supply);
    Ledger ledger(records, true);
    ledger.load();
    REQUIRE(ledger.usable());
    ledger.journal.offer(UINT32_MAX, {123'456, name_of(9)}, true);
    ledger.journal.download(1);
    ledger.journal.failed();
    ledger.journal.download(1);
    ledger.journal.downloaded(name_of(3));
    REQUIRE(ledger.save());

    Ledger again(records, true);
    again.load();
    REQUIRE(again.usable());
    CHECK(again.journal.phase == Phase::verified);
    CHECK(again.journal.high == std::int64_t{UINT32_MAX});
    CHECK(again.journal.last == -1);
    CHECK(again.journal.attempts == 1);
    CHECK(again.journal.slot == 1);
    CHECK(again.journal.artifact == update::Artifact{123'456, name_of(9)});
    CHECK(again.journal.app == name_of(3));
    CHECK(again.journal.changed(UINT32_MAX, {123'456, name_of(8)}));

    const auto good = records.kept[Ledger::key.value];
    const auto unusable = [&records] {
        Ledger bad(records, true);
        bad.load();
        CHECK(bad.journal.phase == Phase::idle);
        return !bad.usable() && !bad.save();
    };
    for (const std::size_t index : {0U, 4U, 5U, 6U, 7U, 13U, 21U}) {
        CAPTURE(index);
        auto &record = records.kept[Ledger::key.value];
        record = good;
        record[index] = 0xEE;
        CHECK(unusable());
    }
    records.kept[Ledger::key.value].assign(good.begin(), good.end() - 1);
    CHECK(unusable());
    records.broken = true;
    CHECK(unusable());
}

TEST_CASE("the permission to lose a foreign image is one exact record of its own") {
    Supply supply;
    PoweredRecords records(supply);
    CHECK_FALSE(update::may_lose_foreign_image(records));
    Ledger ledger(records, true);
    ledger.load();
    REQUIRE(ledger.save());
    CHECK_FALSE(update::may_lose_foreign_image(records));
    REQUIRE(update::allow_losing_foreign_image(records));
    CHECK(update::may_lose_foreign_image(records));
    for (auto &entry : records.kept) {
        if (entry.first != Ledger::key.value) {
            entry.second.back() ^= 1U;
        }
    }
    CHECK_FALSE(update::may_lose_foreign_image(records));
    records.full = true;
    CHECK_FALSE(update::allow_losing_foreign_image(records));
}
