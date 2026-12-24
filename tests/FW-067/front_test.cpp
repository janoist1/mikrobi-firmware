#include <doctest.h>

#include <string>

#include "FW-024/memory_records.hpp"
#include "front.hpp"
#include "mikrobi/ports/settings_part.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using app::Expression;

namespace {
constexpr int minute = 60'000;
} // namespace

TEST_CASE("the front shows what the session wants and counts the taps") {
    Front front;
    front.run(400);
    const auto asleep = front.house.memory;
    front.shared.expression = Expression::listening;
    const auto transfers = front.house.transfers.size();
    front.run(50);
    CHECK(front.house.memory != asleep);
    CHECK(front.house.transfers.size() - transfers <= 24);

    const auto down = static_cast<std::uint32_t>(front.house.time / 1000);
    front.press(500);
    CHECK(front.shared.presses == 1);
    CHECK(front.shared.pressed_ms - down <= 20); // After the debouncing.
    front.press(60);
    CHECK(front.shared.presses == 2);

    for (int i = 0; i < 100 && !front.part->close(); ++i) {
        front.house.time += 2000;
    }
    const auto sent = front.house.transfers.size();
    CHECK(front.part->close());
    CHECK(front.house.transfers.size() == sent);
}

TEST_CASE("a hold turns the volume in the codec, shows it for a while and does not talk") {
    Front front;
    front.run(200);
    CHECK(front.house.left == 40);
    CHECK_FALSE(front.line());
    front.press(1200); // Two steps.
    CHECK(front.shared.volume == 70);
    CHECK(front.house.left == 24);
    CHECK(front.shared.presses == 0);
    front.run(200);
    CHECK(front.line());
    front.run(3000);
    CHECK_FALSE(front.line());
    front.press(900);
    CHECK(front.shared.volume == 60);
}

TEST_CASE("the volume follows a codec that starts again or does not answer") {
    Front front;
    front.run(20);
    const auto once = front.house.writes_i2c;
    front.run(3000);
    CHECK(front.house.writes_i2c == once); // Nothing to do, nothing written.

    front.shared.sound = ports::Shared::Sound::failed;
    front.shared.volume = 80;
    front.run(20);
    CHECK(front.house.writes_i2c == once);
    front.shared.sound = ports::Shared::Sound::running;
    front.run(20);
    CHECK(front.house.left == 16);
    front.shared.sound = ports::Shared::Sound::failed;
    front.run(20);
    front.house.left = 72; // The start wrote an old volume.
    front.shared.sound = ports::Shared::Sound::running;
    front.run(20);
    CHECK(front.house.left == 16);

    front.house.codec_dead = true;
    front.shared.volume = 90;
    const auto before = front.house.writes_i2c;
    front.run(3000);
    CHECK(front.house.writes_i2c - before <= 4); // Once in a second.
    front.house.codec_dead = false;
    front.run(1100);
    CHECK(front.house.left == 8);
}

TEST_CASE("a write that failed halfway is repeated, also for the volume from before") {
    Front front;
    front.run(20);
    REQUIRE(front.house.right == 40);
    front.house.right_failures = 1;
    front.shared.volume = 70;
    front.run(20);
    CHECK(front.house.left == 24);
    CHECK(front.house.right == 40);
    CHECK(front.shared.applied == 50);
    front.shared.volume = 50; // Back again before the next attempt.
    front.run(1100);
    CHECK(front.house.left == 40);
    CHECK(front.shared.applied == 50);
}

TEST_CASE("light and renderer sleep together after five idle minutes") {
    Front front;
    front.shared.expression = Expression::neutral;
    front.idle(4 * minute);
    CHECK(front.house.light == 100);
    front.idle(40'000);
    CHECK(front.house.light == 20);
    CHECK_FALSE(front.part->resting());
    front.idle(25'000);
    CHECK(front.house.light == 0);
    CHECK(front.part->resting());
    front.idle(100);
    const auto transfers = front.house.transfers.size();
    front.idle(10 * minute);
    CHECK(front.house.transfers.size() == transfers);
    CHECK(front.house.light == 0);
}

TEST_CASE("button, wake phrase, turn and cable bring the screen back at once") {
    Front front;
    front.shared.expression = Expression::sleeping; // Offline, and that is no reason to stay lit.
    front.supply.cell(3900);
    for (int reason = 0; reason < 4; ++reason) {
        CAPTURE(reason);
        front.shared.expression = Expression::sleeping;
        front.idle(5 * minute + 1000);
        REQUIRE(front.house.light == 0);
        const auto transfers = front.house.transfers.size();
        switch (reason) {
        case 0:
            front.house.down = true;
            front.idle(50); // The debouncing, at the slow pace.
            break;
        case 1:
            ++front.shared.heard;
            front.idle(10);
            break;
        case 2:
            front.shared.expression = Expression::speaking;
            front.idle(10);
            break;
        default:
            front.supply.cell(3900, true);
            front.idle(2000);
        }
        CHECK(front.house.light == 100);
        front.run(200);
        CHECK(front.house.transfers.size() - transfers >= 40); // The whole picture.
        front.house.down = false;
        front.run(50);
    }
    CHECK(front.shared.presses == 1); // The tap that woke the screen talks too.
}

TEST_CASE("an answer of the robot lights the screen and stands above the volume") {
    Front front;
    front.shared.expression = Expression::sleeping;
    front.idle(5 * minute + 1000);
    REQUIRE(front.house.light == 0);
    front.shared.expression = Expression::error;
    front.shared.notice = cues::Notice::no_wifi;
    front.idle(10);
    CHECK(front.house.light == 100);
    front.run(200);
    CHECK(front.words());
    front.press(900);
    front.run(200);
    CHECK(front.words());
    CHECK(front.line());
    front.shared.notice = cues::Notice::none;
    front.run(200);
    CHECK_FALSE(front.words());
}

TEST_CASE("a long story keeps the screen on, an error and a flapping network do not") {
    Front front;
    front.shared.expression = Expression::speaking;
    front.idle(12 * minute);
    CHECK(front.house.light == 100);
    for (int i = 0; i < 6; ++i) {
        front.shared.expression = i % 2 == 0 ? Expression::error : Expression::neutral;
        front.idle(minute);
    }
    CHECK(front.house.light == 0);
}

TEST_CASE("the battery shows after a press and with the cable, and always while it is low") {
    Front front;
    front.run(2100);
    CHECK_FALSE(front.part->charge());
    front.press(60);
    front.run(200);
    CHECK_FALSE(front.gauge()); // Nothing is known, nothing is claimed.

    front.supply.cell(3870);
    front.run(5100);
    REQUIRE(front.part->charge());
    CHECK(front.part->charge()->percent == 60);
    CHECK_FALSE(front.gauge());
    front.press(60);
    front.run(200);
    CHECK(front.gauge());
    front.run(5000);
    CHECK_FALSE(front.gauge());
    front.supply.cell(3950, true);
    front.run(2200);
    CHECK(front.gauge());
    front.run(5000);
    CHECK_FALSE(front.gauge());

    const auto reads = front.supply.reads;
    front.run(10'000);
    CHECK(front.supply.reads - reads == 5);

    front.supply.cell(3650);
    front.run(20'000);
    CHECK(front.gauge());
}

TEST_CASE("a low battery warns once, when somebody can see it") {
    Front front;
    front.supply.cell(3900);
    front.idle(5 * minute + 1000);
    REQUIRE(front.house.light == 0);
    front.supply.cell(3600);
    front.idle(5 * minute);
    CHECK(front.part->charge()->low);
    CHECK(front.house.light == 0); // It wakes nobody.
    front.press(60);
    front.run(200);
    CHECK(front.line());
    CHECK(front.shared.presses == 1); // And refuses nothing.
    front.run(8200);
    CHECK_FALSE(front.line());
    front.press(60);
    front.run(200);
    CHECK_FALSE(front.line());

    front.supply.cell(3900, true);
    front.run(2200);
    front.supply.cell(3600);
    front.run(2200);
    CHECK(front.line());
}

TEST_CASE("a battery without a good sample for a minute is unknown until the next one") {
    for (const bool answers : {false, true}) { // It fails, or it says what no cell can give.
        CAPTURE(answers);
        Front front;
        const ports::Controls controls{front.shared};
        front.supply.cell(3950, true);
        front.run(2100); // The last good sample is 98 ms old.
        front.supply.cell(0);
        front.supply.works = answers;
        front.idle(59'000);
        front.press(60);
        front.run(200);
        CHECK(front.gauge());
        front.idle(500);
        CHECK(controls.state().battery.has_value());
        CHECK(controls.state().charging);
        front.idle(200); // Now it is a minute.
        CHECK_FALSE(controls.state().battery.has_value());
        CHECK_FALSE(controls.state().charging);
        CHECK_FALSE(front.part->charge());
        front.run(200);
        CHECK_FALSE(front.gauge());

        front.supply.cell(3870);
        front.idle(2000);
        CHECK(controls.state().battery == 60); // Not smoothed with what was before.
        CHECK_FALSE(controls.state().charging);
        front.run(200);
        CHECK(front.gauge()); // The press is less than five seconds ago.
    }
}

TEST_CASE("a low battery stays low over a time without samples and does not warn again") {
    Front front;
    front.supply.cell(3600);
    front.run(200);
    CHECK(front.line());
    front.run(8200);
    front.supply.works = false;
    front.idle(62'000);
    CHECK_FALSE(front.part->charge());
    front.run(200);
    CHECK_FALSE(front.gauge());
    front.supply.cell(3718); // 17 %, which is low only for a battery that was.
    front.run(2200);
    REQUIRE(front.part->charge());
    CHECK(front.part->charge()->low);
    CHECK(front.gauge());
    CHECK_FALSE(front.line());
}

TEST_CASE("the words of the information line fit and are in the alphabet") {
    for (const std::string_view text : {"Hangerő 100%", "Merülök, tölts fel!"}) {
        const auto glyphs = ui::decode_text(text);
        const auto line = ui::fit_line(glyphs, 146);
        REQUIRE(line.size == glyphs.size);
        CHECK(std::equal(line.glyphs.begin(), line.glyphs.begin() + line.size,
                         glyphs.glyphs.begin()));
        const auto box = ui::decode_text("\xff").glyphs[0];
        CHECK(std::count(glyphs.glyphs.begin(), glyphs.glyphs.begin() + line.size, box) == 0);
    }
}

namespace {
struct Memory {
    void run(ports::SettingsPart &part, int ms) {
        for (int i = 0; i < ms; i += 10) {
            clock.us += 10'000;
            part.poll();
        }
    }
    MemoryRecords records;
    ManualClock clock;
};
} // namespace

TEST_CASE("the volume outlives a restart and is written once, in silence") {
    Memory memory;
    auto &records = memory.records;
    {
        ports::Shared shared;
        ports::SettingsPart part(records, memory.clock, shared, true);
        memory.run(part, 10'000);
        CHECK(shared.volume == ports::Shared::first_volume);
        CHECK(records.writes == 0); // The defaults are no reason to write.
        shared.volume = 60;
        memory.run(part, 2000);
        shared.volume = 70;
        memory.run(part, 2000);
        CHECK(records.writes == 0);
        shared.expression = Expression::speaking;
        memory.run(part, 10'000);
        CHECK(records.writes == 0);
        shared.expression = Expression::neutral;
        memory.run(part, 100'000);
        CHECK(records.writes == 1);
    }
    ports::Shared shared;
    ports::SettingsPart part(records, memory.clock, shared, true);
    memory.run(part, 10'000);
    CHECK(shared.volume == 70);
    CHECK(records.writes == 1);
}

TEST_CASE("who turns the volume before it is read keeps it") {
    Memory memory;
    auto &records = memory.records;
    for (const std::uint8_t volume : {std::uint8_t{80}, std::uint8_t{30}}) {
        ports::Shared shared;
        ports::SettingsPart part(records, memory.clock, shared, true);
        shared.volume = volume;
        memory.run(part, 10'000);
        CHECK(shared.volume == volume);
    }
    CHECK(records.writes == 2);
}

TEST_CASE("a store that is broken or full costs the memory and nothing else") {
    for (const bool broken : {true, false}) {
        CAPTURE(broken);
        Memory memory;
        auto &records = memory.records;
        records.broken = broken ? hal::Status::io_error : hal::Status::ok;
        records.full = true;
        ports::Shared shared;
        ports::SettingsPart part(records, memory.clock, shared, true);
        shared.volume = 90;
        memory.run(part, 15 * minute);
        CHECK(shared.volume == 90);
        CHECK(records.writes == (broken ? 0 : 2)); // Again after ten minutes.
        CHECK(records.reads <= 2);
    }
}

TEST_CASE("without a permission to keep settings nothing is read or written") {
    Memory memory;
    auto &records = memory.records;
    const auto start = [&](bool keep, std::uint8_t turned) {
        const auto reads = records.reads;
        ports::Shared shared;
        ports::SettingsPart part(records, memory.clock, shared, keep);
        memory.run(part, 10'000);
        const std::uint8_t first = shared.volume;
        shared.volume = turned;
        memory.run(part, 15 * minute);
        CHECK((records.reads != reads) == keep);
        CHECK(shared.volume == turned); // It works until the next start.
        return first;
    };
    start(true, 70);
    REQUIRE(records.writes == 1);
    CHECK(start(false, 90) == ports::Shared::first_volume);
    CHECK(start(false, 90) == ports::Shared::first_volume);
    CHECK(records.writes == 1);
    CHECK(start(true, 70) == 70);
}

TEST_CASE("the front takes a new look while the robot speaks and repaints all of it") {
    using tools::Knob;
    Front front;
    auto &looks = front.shared.tuning;
    CHECK(looks.wanted(Knob::eyes) == 1);
    CHECK(looks.wanted(Knob::mouth) == 1);
    CHECK(looks.wanted(Knob::colors) == 1);
    front.shared.expression = Expression::speaking;
    front.shared.loudness = 200;
    front.run(1000);
    for (const auto knob : {Knob::eyes, Knob::mouth, Knob::colors}) {
        const auto before = front.house.memory;
        const auto transfers = front.house.transfers.size();
        looks.want(knob, static_cast<std::uint16_t>(3 - looks.wanted(knob)));
        front.run(2);
        CHECK(looks.settled()); // The next step takes it.
        front.run(200);
        CHECK(front.house.memory != before);
        CHECK(front.house.transfers.size() - transfers >= 40); // The whole screen.
    }
    looks.want(Knob::hold, 400);
    looks.want_factory();
    front.run(2);
    CHECK(looks.settled());
    CHECK(looks.applied(Knob::eyes) == 1);
}
