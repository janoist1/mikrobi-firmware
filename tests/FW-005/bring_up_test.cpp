#include <doctest.h>

#include "mikrobi/board/bring_up.hpp"
#include "mikrobi/ui/boot.hpp"
#include "mikrobi/ui/raster.hpp"
#include "spy.hpp"

#include <algorithm>
#include <vector>

namespace {
using namespace mikrobi;
using board::Step;
using hal::Status;
using Log = std::vector<std::string>;

struct Rig {
    test::Spy spy;
    std::vector<std::uint8_t> wire = std::vector<std::uint8_t>(4096);
    std::vector<std::uint16_t> canvas = std::vector<std::uint16_t>(2048);
    ui::Geometry image;
    board::Panel panel;
    board::BringUp bring_up{spy, panel};

    explicit Rig(board::PanelShape shape = test::t25s_shape)
        : image{shape.width(), shape.height()},
          panel(spy, shape, test::tuning, {wire.data(), wire.size()}) {}

    static void paint(void *self, std::uint16_t *pixels, std::uint16_t y,
                      std::uint16_t rows) noexcept {
        const auto image = static_cast<Rig *>(self)->image;
        ui::draw({pixels, image.width, y, rows}, image, ui::Face::offline);
    }
    board::Outcome start() { return bring_up.start({this, paint}, {canvas.data(), canvas.size()}); }
};

// The calls on the board itself. What the panel gets is a step of its own.
Log board_calls(const Log &log) {
    Log calls;
    for (const auto &line : log) {
        for (const char *prefix : {"rail", "light", "open", "close"}) {
            if (line.rfind(prefix, 0) == 0) {
                calls.push_back(line);
            }
        }
    }
    return calls;
}

int index_of(const Log &log, const std::string &line) {
    return static_cast<int>(std::find(log.begin(), log.end(), line) - log.begin());
}

const Log good{"rail off", "light 0",    "open button", "rail on",
               "open i2c", "open panel", "light 100"};
} // namespace

TEST_CASE("the bring-up has one order and ends with a lit frame") {
    for (const auto &shape : {test::t25s_shape, test::synthetic_shape}) {
        Rig rig{shape};
        const auto outcome = rig.start();
        CHECK(outcome.ok());
        CHECK(outcome.status == Status::ok);
        CHECK(board_calls(rig.spy.log) == good);
        CHECK(rig.spy.log.front() == "rail off");
        CHECK(rig.spy.log.back() == "light 100"); // After all pixels.
        CHECK(rig.spy.written() == rig.image.width * rig.image.height);
        REQUIRE(rig.bring_up.markers().first_display);
        CHECK(rig.bring_up.markers().first_display->us == rig.spy.time);
        CHECK_FALSE(rig.bring_up.markers().button);
    }
}

TEST_CASE("the first picture is the offline face, the right way round") {
    Rig rig;
    REQUIRE(rig.start().ok());
    std::vector<std::uint16_t> whole(std::size_t{rig.image.width} * rig.image.height);
    ui::draw({whole.data(), rig.image.width, 0, rig.image.height}, rig.image, ui::Face::offline);
    int wrong = 0;
    int lit = 0;
    for (int y = 0; y < rig.image.height; ++y) {
        for (int x = 0; x < rig.image.width; ++x) {
            const auto expected = whole[static_cast<std::size_t>(y * rig.image.width + x)];
            const auto [column, row] = rig.spy.native(x, y);
            wrong += rig.spy.pixel(column, row) != expected ? 1 : 0;
            lit += expected != 0 ? 1 : 0;
        }
    }
    CHECK(wrong == 0);
    CHECK(lit > 0);
}

TEST_CASE("each failed step has its own error and an exact undo") {
    Rig reference;
    REQUIRE(reference.start().ok());
    const auto &log = reference.spy.log;
    struct Case {
        std::string call;
        Step step;
        Log undo;
    };
    const Log from_panel{"close i2c", "rail off", "close button", "close panel"};
    const std::vector<Case> cases{
        {"rail off", Step::rail_off, {}},
        {"light 0", Step::backlight_dark, {}},
        {"open button", Step::button, {}},
        {"rail on", Step::rail_on, {"rail off", "close button"}},
        {"open i2c", Step::i2c, {"rail off", "close button"}},
        {"open panel", Step::panel_bus, {"close i2c", "rail off", "close button"}},
        {"01", Step::panel_init, from_panel},
        {"f1 12 34", Step::panel_init, from_panel},
        {"send 2c 3552", Step::first_frame, from_panel},
        {"light 100",
         Step::backlight_on,
         {"light 0", "close i2c", "rail off", "close button", "close panel"}},
    };
    for (const auto &item : cases) {
        CAPTURE(item.call);
        const int at = index_of(log, item.call);
        REQUIRE(at < static_cast<int>(log.size()));
        Rig rig;
        rig.spy.fail_at = at;
        const auto outcome = rig.start();
        CHECK(outcome.step == item.step);
        CHECK(outcome.status == Status::io_error);
        // Up to the failure as always, then the undo and nothing else.
        const auto split = rig.spy.log.begin() + at + 1;
        CHECK(std::equal(rig.spy.log.begin(), split, log.begin()));
        CHECK(Log(split, rig.spy.log.end()) == item.undo);
        CHECK_FALSE(rig.bring_up.markers().first_display);
        CHECK_FALSE(rig.bring_up.poll_button());
        // The next try starts from the beginning.
        rig.spy.fail_at = -1;
        rig.spy.log.clear();
        CHECK(rig.start().ok());
        CHECK(board_calls(rig.spy.log) == good);
    }
}

TEST_CASE("a failure at any call leaves rail and backlight off") {
    Rig reference;
    REQUIRE(reference.start().ok());
    const int calls = static_cast<int>(reference.spy.log.size());
    int failures = 0;
    for (int at = 2; at < calls; ++at) { // The first two switch them off.
        if (reference.spy.log[static_cast<std::size_t>(at)].rfind("wait", 0) == 0) {
            continue;
        }
        Rig rig;
        rig.spy.fail_at = at;
        CHECK_FALSE(rig.start().ok());
        ++failures;
        std::string rail;
        std::string light;
        for (const auto &line : rig.spy.log) {
            rail = line.rfind("rail", 0) == 0 ? line : rail;
            light = line.rfind("light", 0) == 0 ? line : light;
        }
        CHECK(rail == "rail off");
        CHECK(light == "light 0");
    }
    CHECK(failures > 100);
}

TEST_CASE("a frame that never ends times out in the dark") {
    Rig rig;
    rig.spy.stuck = true;
    const auto outcome = rig.start();
    CHECK(outcome.step == Step::first_frame);
    CHECK(outcome.status == Status::timed_out);
    CHECK(index_of(rig.spy.log, "light 100") == static_cast<int>(rig.spy.log.size()));
    // Closing the panel never returns on the device, so everything else is off before it.
    const Log end{"close i2c", "rail off", "close button", "close panel", "blocked"};
    REQUIRE(rig.spy.log.size() > end.size());
    CHECK(std::equal(end.rbegin(), end.rend(), rig.spy.log.rbegin()));
    CHECK(index_of(rig.spy.log, "blocked") == static_cast<int>(rig.spy.log.size()) - 1);
}

TEST_CASE("a canvas below one row fails the frame step") {
    Rig rig;
    rig.canvas.resize(rig.image.width - 1U);
    const auto outcome = rig.start();
    CHECK(outcome.step == Step::first_frame);
    CHECK(outcome.status == Status::invalid);
}

TEST_CASE("the button marker keeps the first press") {
    Rig rig;
    REQUIRE(rig.start().ok());
    const auto hold = [&rig](bool down) {
        rig.spy.down = down;
        const auto since = rig.spy.time;
        for (int i = 0; i < 5; ++i) {
            rig.bring_up.poll_button();
            rig.spy.time += 10'000;
        }
        return since;
    };
    hold(false);
    CHECK_FALSE(rig.bring_up.markers().button);
    const auto pressed = hold(true);
    hold(false);
    hold(true);
    REQUIRE(rig.bring_up.markers().button);
    CHECK(rig.bring_up.markers().button->at.us == pressed);
    CHECK_FALSE(rig.bring_up.markers().button->held_at_boot);
}

TEST_CASE("a button held during the bring-up is seen from its first sample") {
    Rig rig;
    rig.spy.down = true;
    const auto powered = rig.spy.time;
    REQUIRE(rig.start().ok());
    const auto edge = rig.bring_up.poll_button();
    REQUIRE(edge);
    CHECK(edge->held_at_boot);
    CHECK(edge->at.us == powered);
    CHECK(rig.bring_up.markers().button->held_at_boot);
}
