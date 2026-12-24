#include <doctest.h>

#include "fake_slots.hpp"
#include "mikrobi/update/trial.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::update;

namespace {
constexpr std::uint64_t step = 100'000;
constexpr Parts all{true, true, true, true, true, true, true, true, 0};

struct Run {
    explicit Run(Role role = Role::update_trial, std::uint64_t began = 5'000)
        : trial(role, {began}) {
        now = began;
    }
    // Until there is a decision or the time is over.
    Health until(const Parts &parts, std::uint64_t end) {
        auto health = Health::waiting;
        while (health == Health::waiting && now < end) {
            now += step;
            health = trial.poll(parts, {now});
        }
        return health;
    }
    Trial trial;
    std::uint64_t now;
};
} // namespace

TEST_CASE("a healthy image proves itself in time, and there is no input for the network") {
    Run run;
    CHECK(run.until(all, UINT64_MAX) == Health::proven);
    CHECK(run.now - 5'000 >= Trial::calm_us);
    CHECK(run.now - 5'000 <= health_us);
    CHECK(run.trial.poll(all, {run.now + step}) == Health::not_asked);
}

TEST_CASE("one missing part is enough to go back") {
    CHECK(missing(all) == nullptr);
    bool Parts::*const parts[] = {&Parts::settings, &Parts::screen, &Parts::sound,
                                  &Parts::button,   &Parts::wake,   &Parts::wifi_driver,
                                  &Parts::tasks,    &Parts::memory};
    for (const auto part : parts) {
        auto broken = all;
        broken.*part = false;
        CAPTURE(missing(broken));
        CHECK(missing(broken) != nullptr);
        Run never;
        CHECK(never.until(broken, UINT64_MAX) == Health::overdue);
        CHECK(never.now - 5'000 > health_us);
        CHECK(never.now - 5'000 <= health_us + step);

        Run late; // It worked, then failed and never came back.
        CHECK(late.until(all, Trial::calm_us) == Health::waiting);
        CHECK(late.until(broken, UINT64_MAX) == Health::overdue);
    }
}

TEST_CASE("a fault starts the calm time again") {
    Run run;
    CHECK(run.until(all, health_us / 6) == Health::waiting);
    auto faulty = all;
    faulty.faults = 1;
    CHECK(run.until(faulty, UINT64_MAX) == Health::proven);
    CHECK(run.now >= health_us / 6 + Trial::calm_us);

    Run hopeless; // A new one every second.
    auto health = Health::waiting;
    while (health == Health::waiting) {
        ++faulty.faults;
        health = hopeless.until(faulty, hopeless.now + 1'000'000);
    }
    CHECK(health == Health::overdue);
}

TEST_CASE("the last moment counts and the one after it does not") {
    for (const std::uint64_t late : {0U, 1U}) {
        CAPTURE(late);
        Trial trial(Role::update_trial, {0});
        CHECK(trial.poll(all, {health_us - Trial::calm_us}) == Health::waiting);
        CHECK(trial.poll(all, {health_us + late}) == (late ? Health::overdue : Health::proven));
    }
}

TEST_CASE("nothing but an update confirms itself") {
    for (const auto role : {Role::confirmed, Role::cable_trial, Role::unmanaged}) {
        Trial trial(role, {0});
        for (std::uint64_t now = 0; now < 3 * health_us; now += step) {
            REQUIRE(trial.poll(all, {now}) == Health::not_asked);
        }
    }
}

namespace {
// Slot 0 runs the confirmed image 1, and the update to image 2 is selected.
struct Robot {
    explicit Robot(int ends_before = -1) {
        slots.place(0, make_image("mikrobi_firmware", 9000, 1));
        slots.place(1, make_image("mikrobi_firmware", 9000, 2));
        slots.entries = {{{1, SlotState::valid}, {2, SlotState::fresh}}};
        Ledger ledger(records, true);
        ledger.load();
        ledger.journal.phase = Phase::selected;
        ledger.journal.high = 0;
        ledger.journal.slot = 1;
        ledger.journal.app = name_of(2);
        REQUIRE(ledger.save());
        slots.boot();
        supply.ends_before = ends_before;
    }
    Boot start(Cause cause, Ledger &ledger) {
        ledger.load();
        SlotView view;
        slots.look(view);
        return settle(cause, view, slots.running_app(), ledger);
    }
    Supply supply;
    PoweredRecords records{supply};
    FakeSlots slots{supply};
};
} // namespace

TEST_CASE("a power cut at any moment of the confirmation leaves one clear answer") {
    int confirmed = 0, back = 0;
    for (int cut = 0;; ++cut) {
        CAPTURE(cut);
        Robot robot(cut);
        Ledger ledger(robot.records, true);
        robot.start(Cause::restarted, ledger);
        confirm(robot.slots, ledger);
        const bool all_done = !robot.supply.out;

        REQUIRE(robot.slots.boot());
        Ledger next(robot.records, true);
        const auto boot = robot.start(Cause::ordinary, next);
        CHECK(boot.role == Role::confirmed);
        CHECK(next.journal.phase == Phase::idle);
        CHECK(next.journal.last == 0);
        if (robot.slots.running == 1) {
            CHECK(next.journal.outcome == Outcome::confirmed);
            ++confirmed;
        } else {
            CHECK(next.journal.outcome == Outcome::rolled_back);
            ++back;
        }
        if (all_done) {
            break;
        }
    }
    CHECK(confirmed == 2); // Without the last record, and with everything.
    CHECK(back == 3);
}

TEST_CASE("an image that gives up is gone after any power cut") {
    for (int cut = 0; cut < 6; ++cut) {
        CAPTURE(cut);
        Robot robot(cut);
        Ledger ledger(robot.records, true);
        CHECK(robot.start(Cause::restarted, ledger).role == Role::update_trial);
        give_up(robot.slots, ledger);
        REQUIRE(robot.slots.boot());
        CHECK(robot.slots.running == 0);
        Ledger next(robot.records, true);
        const auto boot = robot.start(Cause::restarted, next);
        CHECK(next.journal.outcome == Outcome::rolled_back);
        CHECK((boot.hold == false || cut < 4)); // A restart after a cut supply does not exist.
    }
}
