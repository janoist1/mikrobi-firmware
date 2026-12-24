#include <doctest.h>

#include <string>

#include "FW-005/spy.hpp"
#include "FW-024/memory_records.hpp"
#include "mikrobi/ports/board_clock.hpp"
#include "mikrobi/ports/settings_part.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using app::Expression;

namespace {
constexpr int minute = 60'000;

// Volts as a test sets them. No battery circuit at first.
struct ToldSupply final : power::Supply {
    bool read(power::Sample &sample) noexcept override {
        ++reads;
        sample = says;
        return works;
    }
    void cell(int millivolts, bool cable = false) {
        works = true;
        says = {static_cast<std::uint16_t>(millivolts / 2),
                static_cast<std::uint16_t>(cable ? 2400 : 1270)};
    }
    power::Sample says{};
    bool works = false;
    int reads = 0;
};

// Remembers the volume registers and the light, which the log of the spy only names.
struct House final : Spy {
    Status transfer_i2c(std::uint8_t address, const std::uint8_t *out, std::size_t out_bytes,
                        std::uint8_t *in, std::size_t in_bytes,
                        std::uint32_t timeout_us) noexcept override {
        ++transfers_i2c;
        if (codec_dead) {
            return Status::io_error;
        }
        if (out_bytes == 2 && out[0] == 0x1a) {
            left = out[1];
        }
        return Spy::transfer_i2c(address, out, out_bytes, in, in_bytes, timeout_us);
    }
    Status set_backlight(std::uint8_t percent) noexcept override {
        light = percent;
        return Spy::set_backlight(percent);
    }
    int left = -1;
    int light = -1;
    int transfers_i2c = 0;
    bool codec_dead = false;
};

struct Front {
    Front() {
        const board::Painter painter{
            nullptr, [](void *, std::uint16_t *, std::uint16_t, std::uint16_t) noexcept {}};
        REQUIRE(board.start(painter, {pool[0].data(), pool[0].size()}).ok());
        shared.sound = ports::Shared::Sound::running;
        part.emplace(ports::FrontPart::Board{board, panel, codec, supply}, clock, pool, 1, shared);
    }
    ~Front() {
        for (int i = 0; i < 100 && !part->close(); ++i) {
            house.time += 2000;
        }
        CHECK(part->close());
        CHECK_FALSE(house.overflowed);
    }
    void run(int ms) {
        for (int i = 0; i < ms; i += 2) {
            house.time += 2000;
            part->poll();
        }
    }
    // As the task does it, so that minutes stay cheap.
    void idle(int ms) {
        for (int i = 0; i < ms; i += 10) {
            house.time += 10'000;
            part->poll();
        }
    }
    void press(int ms) {
        house.down = true;
        run(ms);
        house.down = false;
        run(50);
    }
    // Pixels that are not black between two rows and columns of the image.
    int lit(int from_x, int to_x, int from_y, int to_y) const {
        int count = 0;
        for (int y = from_y; y < to_y; ++y) {
            for (int x = from_x; x < to_x; ++x) {
                const auto [column, row] = house.native(x, y);
                count += house.pixel(column, row) != 0 ? 1 : 0;
            }
        }
        return count;
    }
    bool line() const { return lit(0, 296, 214, 240) != 0; } // The information line.
    bool gauge() const { return lit(264, 296, 0, 26) != 0; } // The battery.

    House house;
    std::array<std::uint8_t, 4096> wire{};
    ui::StripPool pool{};
    board::Panel panel{house, t25s_shape, tuning, {wire.data(), wire.size()}};
    board::BringUp board{house, panel};
    board::I2cBus bus{house};
    audio::driver::Es8388 codec{bus, 0x10};
    ToldSupply supply;
    ports::BoardClock clock{house};
    ports::Shared shared;
    std::optional<ports::FrontPart> part;
};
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

    front.press(60);
    CHECK(front.shared.presses == 1);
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
    const auto once = front.house.transfers_i2c;
    front.run(3000);
    CHECK(front.house.transfers_i2c == once); // Nothing to do, nothing on the bus.

    front.shared.sound = ports::Shared::Sound::failed;
    front.shared.volume = 80;
    front.run(20);
    CHECK(front.house.transfers_i2c == once);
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
    const auto before = front.house.transfers_i2c;
    front.run(3000);
    CHECK(front.house.transfers_i2c - before <= 4); // Once in a second.
    front.house.codec_dead = false;
    front.run(1100);
    CHECK(front.house.left == 8);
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
