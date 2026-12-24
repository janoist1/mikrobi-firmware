#include <doctest.h>

#include "fakes.hpp"

namespace {
using namespace mikrobi::test;

struct Bench {
    Chip chip;
    mikrobi::board::I2cBus bus{chip};
    Es8388 codec{bus, mikrobi::board::t25s::audio::i2c_address};
};
} // namespace

TEST_CASE("the set-up follows the user guide and stays muted") {
    Bench bench;
    REQUIRE(bench.codec.attenuate(40) == Status::ok);
    bench.chip.writes.clear();
    REQUIRE(bench.codec.start() == Status::ok);
    CHECK(bench.chip.address == 0x10);
    const auto &writes = bench.chip.writes;
    REQUIRE(writes.size() == 29);
    CHECK(writes[0] == std::pair{0x19, 0x36});
    CHECK(writes[28] == std::pair{0x02, 0x00}); // The digital part starts last.
    const std::map<int, int> expected{
        {0x00, 0x05}, {0x01, 0x40}, {0x02, 0x00}, {0x03, 0x00}, {0x04, 0x3c}, {0x08, 0x00},
        {0x09, 0x88}, {0x0a, 0x00}, {0x0c, 0x0c}, {0x0d, 0x02}, {0x0f, 0x30}, {0x10, 0x00},
        {0x11, 0x00}, {0x17, 0x18}, {0x18, 0x02}, {0x19, 0x36}, {0x1a, 0x28}, {0x1b, 0x28},
        {0x26, 0x00}, {0x27, 0xb8}, {0x28, 0x38}, {0x29, 0x38}, {0x2a, 0xb8}, {0x2b, 0x80},
        {0x2e, 0x1e}, {0x2f, 0x1e}, {0x30, 0x1e}, {0x31, 0x1e}};
    CHECK(bench.chip.registers == expected);
}

TEST_CASE("volume and mute reach both channels and stay inside the range of the chip") {
    Bench bench;
    CHECK(bench.codec.attenuate(0) == Status::ok);
    CHECK(bench.chip.registers[0x1a] == 0);
    CHECK(bench.chip.registers[0x1b] == 0);
    CHECK(bench.codec.attenuate(192) == Status::ok);
    CHECK(bench.chip.registers[0x1a] == 192);
    CHECK(bench.chip.registers[0x1b] == 192);
    bench.chip.writes.clear();
    CHECK(bench.codec.attenuate(193) == Status::invalid);
    CHECK(bench.chip.writes.empty());
    CHECK(bench.codec.mute(false) == Status::ok);
    CHECK(bench.chip.registers[0x19] == 0x32);
    CHECK(bench.codec.mute(true) == Status::ok);
    CHECK(bench.chip.registers[0x19] == 0x36);
}

TEST_CASE("a set-up without a chosen volume is at its lowest") {
    Bench bench;
    REQUIRE(bench.codec.start() == Status::ok);
    CHECK(bench.chip.registers[0x1a] == 192);
    CHECK(bench.chip.registers[0x1b] == 192);
}

TEST_CASE("the set-up stops at the first error, the power-down tries every step") {
    Bench whole;
    REQUIRE(whole.codec.start() == Status::ok);
    const auto count = static_cast<int>(whole.chip.writes.size());
    for (int i = 0; i < count; ++i) {
        CAPTURE(i);
        Bench bench;
        bench.chip.fail_write = i;
        CHECK(bench.codec.start() == Status::io_error);
        CHECK(static_cast<int>(bench.chip.writes.size()) == i + 1);
    }
    Bench bench;
    bench.chip.fail_write = 0;
    CHECK(bench.codec.stop() == Status::io_error);
    CHECK(bench.chip.writes ==
          std::vector<std::pair<int, int>>{
              {0x0f, 0x34}, {0x19, 0x36}, {0x02, 0xf3}, {0x03, 0xfc}, {0x04, 0xc0}});
}

TEST_CASE("a check only passes a chip that has power and sound, and it writes nothing") {
    Bench bench;
    REQUIRE(bench.codec.start() == Status::ok);
    CHECK(bench.codec.check() == Status::unavailable); // Still muted.
    REQUIRE(bench.codec.mute(false) == Status::ok);
    const auto writes = bench.chip.writes.size();
    CHECK(bench.codec.check() == Status::ok);
    for (const int number : {0x02, 0x03, 0x04, 0x19}) {
        CAPTURE(number);
        const int before = bench.chip.registers[number];
        bench.chip.registers[number] = before ^ 0x04;
        CHECK(bench.codec.check() == Status::unavailable);
        bench.chip.registers[number] = before;
    }
    bench.chip.reset();
    CHECK(bench.codec.check() == Status::unavailable);
    bench.chip.answers_at = UINT64_MAX;
    const auto reads = bench.chip.probes;
    CHECK(bench.codec.check() == Status::io_error);
    CHECK(bench.chip.probes == reads + 1); // A dead bus costs one time limit, not four.
    CHECK(bench.chip.writes.size() == writes);
}
