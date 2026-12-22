#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_timer.h>

#include "console.hpp"
#include "sim.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

// The keys of the interactive window, pressed through the SDL event queue of the dummy driver.

namespace {
void press(SDL_Scancode code) {
    for (const bool down : {true, false}) {
        SDL_Event event{};
        event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        event.key.timestamp = SDL_GetTicksNS();
        event.key.scancode = code;
        event.key.down = down;
        REQUIRE(SDL_PushEvent(&event));
    }
}
} // namespace

TEST_CASE("each key of the window does what the help line says") {
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    Setup setup;
    setup.plan.turns[0].reply_samples = 48'000;
    VirtualSim sim(setup);
    const auto console = app::make_console(sim.clock);
    app::Options options;
    options.window = true;
    REQUIRE(console->open(options));
    const auto &link = sim.robot->link();
    const auto until = [&](auto done) {
        return sim.until([&] {
            console->step(*sim.robot);
            return done();
        });
    };
    const auto completed = [&](std::uint32_t turns) {
        return until([&] { return link.counts().completed == turns; });
    };
    REQUIRE(until([&] { return link.online(); }));

    press(SDL_SCANCODE_W);
    REQUIRE(completed(1));
    CHECK(link.counts().scripted_wakes == 1);
    CHECK(link.counts().uploads == 1);

    press(SDL_SCANCODE_G);
    REQUIRE(completed(2));
    CHECK(link.counts().scripted_wakes == 2);
    CHECK(link.counts().uploads == 1); // A greeting has no capture.

    press(SDL_SCANCODE_SPACE);
    REQUIRE(until([&] { return link.state().phase == Phase::playing; }));
    CHECK(link.counts().scripted_wakes == 2);
    CHECK(link.counts().uploads == 2);
    press(SDL_SCANCODE_C);
    REQUIRE(until([&] { return link.counts().settled_cancels == 1; }));

    press(SDL_SCANCODE_Q);
    REQUIRE(until([&] { return sim.robot->outcome() == app::Outcome::completed; }));
    REQUIRE(sim.finish());
    console->face()->close();
    bool closed = false;
    CHECK(sim.until(
        [&] { return closed = closed || (console->face()->close() && console->close()); }));
}
