#include <doctest.h>

#include "fake_slots.hpp"
#include "mikrobi/board/button.hpp"
#include "mikrobi/power/volume.hpp"
#include "mikrobi/update/hand_back.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using update::HandBack;
using Step = HandBack::Step;

namespace {
constexpr std::uint64_t ms = 1000, s = 1000 * ms;

struct Press {
    std::uint64_t from, to;
};
struct Result {
    Step step;
    std::uint64_t at;
    int taps, turns; // What the talk button of the robot made of the rest of the edges.
};

// The contact through the debouncer of the board, into the offer and then into the robot, for 20
// seconds. Time starts when the offer is on the screen.
Result play(const std::vector<Press> &presses, bool possible = true) {
    constexpr std::uint64_t shown = 600 * ms;
    board::Debouncer debouncer(20 * ms);
    HandBack hand_back(possible, {shown});
    power::TalkButton talk;
    Result result{Step::offered, 0, 0, 0};
    std::uint8_t volume = 50;
    for (std::uint64_t t = 0; t < 20 * s; t += 2 * ms) {
        const hal::MonotonicTime now{shown + t};
        const bool contact = std::any_of(presses.begin(), presses.end(), [t](const Press &press) {
            return t >= press.from && t < press.to;
        });
        const auto edge = debouncer.sample(contact, now);
        if (result.step == Step::confirmed) {
            CHECK_FALSE(contact); // Whenever the chip restarts, the button is up.
            return result;
        }
        if (result.step == Step::over) { // As ports::ButtonPort and FrontPart.
            if (edge && edge->edge == hal::ButtonEdge::pressed && !edge->held_at_boot) {
                talk.press(edge->at);
            } else if (edge && edge->edge == hal::ButtonEdge::released) {
                result.taps += talk.release(edge->at) ? 1 : 0;
            }
            result.turns += talk.turn(volume, now) ? 1 : 0;
            continue;
        }
        result.step = hand_back.poll(edge, now);
        result.at = t;
    }
    return result;
}
} // namespace

TEST_CASE("the hold for the way back never meets another use of the button") {
    const struct {
        const char *name;
        std::vector<Press> presses;
        Step end;
        std::uint64_t earliest, latest;
        int taps, turns;
    } table[] = {
        {"nobody presses", {}, Step::over, 2 * s, 2 * s + 10 * ms, 0, 0},
        {"held for ten seconds", {{s, 11 * s + 100 * ms}}, Step::confirmed, 11 * s, 12 * s, 0, 0},
        {"held on, the restart waits", {{s, 15 * s}}, Step::confirmed, 15 * s, 16 * s, 0, 0},
        {"let go a little early", {{s, 10 * s + 900 * ms}}, Step::over, 10 * s, 11 * s, 0, 0},
        {"a tap during the offer starts the robot, without a turn",
         {{s, s + 200 * ms}},
         Step::over,
         s,
         2 * s,
         0,
         0},
        {"a hold that would turn the volume", {{s, 3 * s}}, Step::over, 3 * s, 4 * s, 0, 0},
        {"in two halves",
         {{s, 6 * s}, {6 * s + 500 * ms, 11 * s}},
         Step::over,
         6 * s,
         7 * s,
         0,
         1 + (4500 - 700) / 350},
        // The button was down before the app could look, as after a start with the button held.
        {"down from the start, for ever", {{0, 20 * s}}, Step::over, 2 * s, 3 * s, 0, 0},
        {"down from the start, then up", {{0, s}}, Step::over, 2 * s, 3 * s, 0, 0},
        {"down from the start, then a real hold",
         {{0, s}, {s + 500 * ms, 12 * s}},
         Step::confirmed,
         12 * s,
         13 * s,
         0,
         0},
        {"a bouncing contact",
         {{s, s + 4 * ms}, {s + 8 * ms, 11 * s + 100 * ms}},
         Step::confirmed,
         11 * s,
         12 * s,
         0,
         0},
        // Afterwards the button is the talk button again, whoever is speaking.
        {"a tap after the offer", {{3 * s, 3 * s + 200 * ms}}, Step::over, 2 * s, 3 * s, 1, 0},
        {"ten seconds after the offer turn the volume",
         {{3 * s, 13 * s}},
         Step::over,
         2 * s,
         3 * s,
         0,
         27},
    };
    for (const auto &row : table) {
        CAPTURE(row.name);
        const auto got = play(row.presses);
        CHECK(got.step == row.end);
        CHECK(got.at >= row.earliest);
        CHECK(got.at <= row.latest);
        CHECK(got.taps == row.taps);
        CHECK(got.turns == row.turns);
    }
    // Without an image to return to nothing is offered, and nothing waits.
    const auto nothing = play({{s, 12 * s}}, false);
    CHECK(nothing.step == Step::over);
    CHECK(nothing.at == 0);
}

TEST_CASE("the screen can show how far the hold is") {
    HandBack hand_back(true, {0});
    CHECK(hand_back.held({0}) == 0);
    hand_back.poll(board::Edge{hal::ButtonEdge::pressed, {s}, false}, {s});
    CHECK(hand_back.held({6 * s}) == 50);
    hand_back.poll(std::nullopt, {11 * s});
    CHECK(hand_back.held({12 * s}) == 100);
}

TEST_CASE("the way back needs a confirmed and complete image, also a legacy one") {
    using update::SlotState;
    for (const char *project : {"mikrobi_firmware", "xiaozhi"}) {
        for (const auto own : {SlotState::valid, SlotState::fresh}) {
            Supply supply;
            FakeSlots slots(supply);
            slots.place(0, make_image(project, 9000, 1));
            slots.place(1, make_image("mikrobi_firmware", 9000, 2));
            slots.entries = {{{1, SlotState::valid}, {2, own}}};
            REQUIRE(slots.boot());
            REQUIRE(slots.running == 1);
            update::SlotView view;
            slots.look(view);
            CHECK(view.can_return);
            CHECK(slots.reject_running() == Status::ok);
            REQUIRE(slots.boot());
            CHECK(slots.running == 0);
            slots.look(view);
            CHECK(view.own() == SlotState::valid); // As the legacy release needs it.
        }
    }
    Supply supply;
    FakeSlots slots(supply);
    slots.place(1, make_image("mikrobi_firmware", 9000, 2));
    slots.entries = {{{1, SlotState::valid}, {2, SlotState::valid}}};
    slots.boot();
    CHECK(slots.reject_running() == Status::unavailable); // Slot 0 is empty.
    CHECK(slots.entries[1].state == SlotState::valid);
}
