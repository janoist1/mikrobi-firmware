#include <doctest.h>

#include "FW-005/spy.hpp"
#include "mikrobi/diagnostics/journal.hpp"
#include "mikrobi/startup/startup.hpp"

#include <functional>

using namespace mikrobi;
using namespace mikrobi::test;
using startup::State;

namespace {
using Log = std::vector<std::string>;

// Writes into the log of the board, so that one list has the whole order.
struct FakeMachine final : startup::Machine {
    explicit FakeMachine(Spy &board) : spy(board) {}

    startup::Reset reset_reason() noexcept override {
        call("ask");
        return reset;
    }
    bool another_image_failed() noexcept override { return fallback; }
    diag::Recorder &start_diagnostics() noexcept override {
        call("diagnostics");
        return recorder;
    }
    bool start_robot() noexcept override {
        call("robot");
        robot_at = spy.time;
        return starts;
    }
    bool stop_robot() noexcept override {
        call("stop robot");
        return stops;
    }
    startup::Vitals vitals() noexcept override { return now; }
    void restart() noexcept override { call("restart"); }

    void call(const std::string &name) {
        spy.log.push_back(name);
        if (during) {
            during(name);
        }
    }

    Spy &spy;
    startup::Reset reset = startup::Reset::power_on;
    bool fallback = false;
    bool starts = true, stops = true;
    startup::Vitals now;
    std::uint64_t robot_at = 0;
    std::function<void(const std::string &)> during;
    diag::Slots slots{};
    diag::Recorder recorder{&slots};
};

struct Rig {
    Spy spy;
    std::array<std::uint8_t, 4096> wire{};
    ui::StripPool strips{};
    board::Panel panel{spy, t25s_shape, tuning, {wire.data(), wire.size()}};
    board::BringUp bring_up{spy, panel};
    FakeMachine machine{spy};
    startup::Startup start{spy, bring_up, panel, strips, machine};

    State run() {
        return start.run(
            {nullptr,
             [](void *, std::uint16_t *pixels, std::uint16_t, std::uint16_t rows) noexcept {
                 std::fill_n(pixels, std::size_t{rows} * t25s_shape.width(), std::uint16_t{0});
             }});
    }
    bool has(const std::string &call) const { return count(call) != 0; }
    std::ptrdiff_t count(const std::string &call) const {
        return std::count(spy.log.begin(), spy.log.end(), call);
    }
    std::string last(const std::string &prefix) const {
        const auto found = std::find_if(spy.log.rbegin(), spy.log.rend(), [&](const auto &call) {
            return call.compare(0, prefix.size(), prefix) == 0;
        });
        return found == spy.log.rend() ? "" : *found;
    }
    bool dark() const { return last("rail") == "rail off" && last("light") == "light 0"; }
    // Without the panel commands and the waits.
    Log order() const {
        Log calls;
        std::copy_if(
            spy.log.begin(), spy.log.end(), std::back_inserter(calls), [](const auto &call) {
                return call.compare(0, 5, "send ") != 0 && call.compare(0, 5, "wait ") != 0 &&
                       (call.size() < 2 ||
                        std::isxdigit(static_cast<unsigned char>(call[0])) == 0 ||
                        std::isxdigit(static_cast<unsigned char>(call[1])) == 0);
            });
        return calls;
    }
    diag::Turn boot() {
        diag::Journal journal;
        journal.poll(machine.recorder);
        REQUIRE(journal.size() == 1);
        CHECK(journal[0].origin == diag::Origin::boot);
        return journal[0];
    }
};
const Log board_up{"rail off", "light 0",    "open button", "rail on",
                   "open i2c", "open panel", "light 100"};

Log operator+(Log left, const Log &right) {
    left.insert(left.end(), right.begin(), right.end());
    return left;
}
} // namespace

TEST_CASE("a normal start shows the eyes, then starts diagnostics and the robot last") {
    Rig rig;
    CHECK(rig.run() == State::running);
    CHECK(rig.order() == Log{"ask"} + board_up + Log{"diagnostics", "robot"});
    CHECK(rig.start.poll());

    const auto boot = rig.boot();
    CHECK(boot.at_us(diag::Event::reset) == 0);
    CHECK(boot.at_us(diag::Event::app_entry) == 1000);
    CHECK(boot.at_us(diag::Event::first_visible_flush) == rig.bring_up.markers().first_display->us);
    CHECK_FALSE(boot.at_us(diag::Event::hello_complete));
    CHECK_FALSE(boot.outcome);
}

TEST_CASE("every failure of the board ends dark, without a robot and without a second try") {
    std::size_t calls = 0;
    {
        Rig rig;
        rig.run();
        calls = rig.spy.log.size() - 2; // Without diagnostics and robot.
    }
    REQUIRE(calls > 50);
    for (std::size_t i = 1; i < calls; ++i) {
        CAPTURE(i);
        Rig rig;
        rig.spy.fail_at = static_cast<int>(i);
        const auto state = rig.run();
        if (state == State::running) { // A wait is in the log too, but it cannot fail.
            CHECK(rig.spy.log[i].compare(0, 5, "wait ") == 0);
            continue;
        }
        CHECK(state == State::dark);
        CHECK(rig.dark());
        CHECK_FALSE(rig.start.board().ok());
        CHECK_FALSE(rig.has("robot"));
        CHECK_FALSE(rig.has("restart"));
        CHECK(rig.boot().outcome == diag::Outcome::failed);
        const auto size = rig.spy.log.size();
        CHECK_FALSE(rig.start.poll());
        CHECK(rig.spy.log.size() == size);
    }
}

TEST_CASE("only a reset by the image itself holds the next start") {
    using startup::Reset;
    const std::vector<Reset> own{Reset::software,      Reset::panic,    Reset::interrupt_watchdog,
                                 Reset::task_watchdog, Reset::brownout, Reset::cpu_lockup};
    // The flash tool starts the app with other_watchdog.
    const std::vector<Reset> ordinary{
        Reset::unknown,    Reset::power_on,    Reset::external, Reset::other_watchdog,
        Reset::deep_sleep, Reset::sdio,        Reset::usb,      Reset::jtag,
        Reset::efuse,      Reset::power_glitch};
    CHECK(own.size() + ordinary.size() == static_cast<std::size_t>(Reset::cpu_lockup) + 1);
    const auto check = [](const std::vector<Reset> &reasons, State expected) {
        for (const auto reason : reasons) {
            CAPTURE(static_cast<int>(reason));
            Rig rig;
            rig.machine.reset = reason;
            CHECK(rig.run() == expected);
            CHECK(rig.start.reset() == reason);
        }
    };
    check(own, State::held);
    check(ordinary, State::running);
}

TEST_CASE("after a failed run nothing starts and everything is dark") {
    Rig rig;
    rig.machine.reset = startup::Reset::panic;
    CHECK(rig.run() == State::held);
    CHECK(rig.spy.log == Log{"ask", "light 0", "rail off"});
    CHECK_FALSE(rig.start.poll());
}

TEST_CASE("the image before a failed one starts normally") {
    Rig rig;
    rig.machine.reset = startup::Reset::panic;
    rig.machine.fallback = true;
    CHECK(rig.run() == State::running);
    CHECK(rig.order() == Log{"ask"} + board_up + Log{"diagnostics", "robot"});
}

TEST_CASE("a robot that does not start leaves an error face") {
    Rig rig;
    rig.machine.starts = false;
    std::vector<std::uint32_t> before;
    rig.machine.during = [&](const std::string &name) {
        if (name == "robot") {
            before = rig.spy.memory;
        }
    };
    CHECK(rig.run() == State::error_face);
    CHECK(rig.spy.memory != before);
    CHECK(rig.last("light") == "light 100");
    CHECK_FALSE(rig.has("restart"));
    CHECK(rig.boot().outcome == diag::Outcome::failed);

    // Nobody runs who could have said this.
    rig.machine.now.audio = true;
    CHECK(rig.start.poll());
    rig.spy.time += startup::Health::stable_us;
    CHECK(rig.start.poll());
    CHECK_FALSE(rig.start.healthy());
    rig.start.request_stop();
    CHECK_FALSE(rig.start.poll());
    CHECK(rig.start.state() == State::stopped);
    CHECK(rig.dark());
    CHECK_FALSE(rig.has("stop robot"));
}

TEST_CASE("an error face that cannot be shown ends dark") {
    Rig rig;
    rig.machine.starts = false;
    SUBCASE("the panel refuses") {
        rig.machine.during = [&](const std::string &name) {
            if (name == "robot") {
                rig.spy.fail_at = static_cast<int>(rig.spy.log.size());
            }
        };
    }
    SUBCASE("a transfer never ends") {
        rig.machine.during = [&](const std::string &name) { rig.spy.stuck = name == "robot"; };
    }
    CHECK(rig.run() == State::dark);
    CHECK(rig.spy.time - rig.machine.robot_at <= 510'000);
    CHECK(rig.dark());
    CHECK_FALSE(rig.has("close panel")); // It could block for good.
    CHECK_FALSE(rig.start.poll());
}

TEST_CASE("a stop during any step ends dark before the next one") {
    Rig rig;
    Log expected;
    const Log away{"light 0", "close i2c", "rail off"};
    std::string step;
    SUBCASE("first question") {
        step = "ask";
        expected = {"ask", "light 0", "rail off"};
    }
    SUBCASE("diagnostics") {
        step = "diagnostics";
        expected = Log{"ask"} + board_up + Log{"diagnostics"} + away;
    }
    SUBCASE("robot") {
        step = "robot";
        expected = Log{"ask"} + board_up + Log{"diagnostics", "robot", "stop robot"} + away;
    }
    rig.machine.during = [&](const std::string &name) {
        if (name == step) {
            rig.start.request_stop();
        }
    };
    rig.run();
    CHECK_FALSE(rig.start.poll());
    CHECK(rig.start.state() == State::stopped);
    CHECK(rig.order() == expected);
    CHECK_FALSE(rig.start.poll());
    CHECK(rig.order() == expected);
}

TEST_CASE("a stop during the bring-up waits for its end") {
    Rig rig;
    const auto stop = [](void *self, std::uint16_t *, std::uint16_t, std::uint16_t) noexcept {
        static_cast<startup::Startup *>(self)->request_stop();
    };
    CHECK(rig.start.run({&rig.start, stop}) == State::stopped);
    CHECK(rig.order() ==
          Log{"ask"} + board_up + Log{"diagnostics", "light 0", "close i2c", "rail off"});
    CHECK(rig.boot().outcome == diag::Outcome::cancelled);
}

TEST_CASE("a robot that does not stop is silenced and the chip restarts once") {
    Rig rig;
    rig.machine.stops = false;
    REQUIRE(rig.run() == State::running);
    rig.start.request_stop();
    CHECK_FALSE(rig.start.poll());
    CHECK(rig.start.state() == State::restarting);
    // Nothing is closed, because a task may still use it.
    CHECK(rig.order() ==
          Log{"ask"} + board_up +
              Log{"diagnostics", "robot", "stop robot", "light 0", "rail off", "restart"});
    CHECK_FALSE(rig.start.poll());
    CHECK(rig.count("restart") == 1);
    CHECK(rig.boot().outcome == diag::Outcome::failed);
}

TEST_CASE("a robot that is ready late is marked once, and the wait is no failure") {
    Rig rig;
    REQUIRE(rig.run() == State::running);
    const auto calls = rig.spy.log.size();
    for (int minute = 0; minute < 60; ++minute) {
        rig.spy.time += 60'000'000;
        REQUIRE(rig.start.poll());
    }
    CHECK(rig.spy.log.size() == calls);
    CHECK(rig.start.state() == State::running);
    const auto at = rig.spy.time;
    rig.machine.now.ready = hal::MonotonicTime{at};
    CHECK(rig.start.poll());
    rig.machine.now.ready = hal::MonotonicTime{at - 1};
    CHECK(rig.start.poll());
    CHECK(rig.boot().at_us(diag::Event::hello_complete) == at);
}

TEST_CASE("health needs no server, ends the boot once and changes nothing else") {
    Rig rig;
    REQUIRE(rig.run() == State::running);
    const auto calls = rig.spy.log.size();
    rig.machine.now.audio = true;
    rig.start.poll();
    CHECK_FALSE(rig.start.healthy());
    rig.spy.time += startup::Health::stable_us;
    rig.start.poll();
    CHECK(rig.start.healthy());
    ++rig.machine.now.faults;
    CHECK(rig.start.poll());
    CHECK_FALSE(rig.start.healthy());
    CHECK(rig.start.state() == State::running);
    CHECK(rig.spy.log.size() == calls);
    rig.spy.time += startup::Health::stable_us;
    rig.start.poll();
    REQUIRE(rig.start.healthy());
    rig.start.request_stop();
    rig.start.poll();
    CHECK_FALSE(rig.start.healthy());

    // Neither the fault nor the stop changes the first result.
    std::vector<diag::Entry> ends;
    for (diag::Entry entry; rig.machine.recorder.take(entry);) {
        if (entry.kind == diag::Entry::Kind::finish) {
            ends.push_back(entry);
        }
    }
    REQUIRE(ends.size() == 1);
    CHECK(ends[0].what == static_cast<std::uint8_t>(diag::Outcome::ok));
}
