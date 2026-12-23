#include <doctest.h>

#include "allocation.hpp"
#include "fakes.hpp"

#include <thread>

namespace {
using namespace mikrobi::test;
using mikrobi::board::Slot;

bool matches(const Block &block, std::uint64_t position) {
    for (unsigned i = 0; i < block.size(); ++i) {
        if (block[i] != voice(Rig::origin + position + i)) {
            return false;
        }
    }
    return true;
}

// Reads until nothing is left.
std::vector<Captured> drain(Rig &rig, bool &right) {
    std::vector<Captured> all;
    Block block{};
    Captured info{};
    while (rig.duplex.read(block, info) == Status::ok) {
        right = right && matches(block, info.first.value);
        all.push_back(info);
    }
    return all;
}
} // namespace

TEST_CASE("each block is 240 microphone frames and 10 ms, also after many rounds of the ring") {
    static_assert(mikrobi::board::t25s::audio::input_slots[0] == Slot::microphone);
    Rig rig;
    REQUIRE(rig.start());
    bool right = true;
    auto last = Captured{};
    std::uint64_t count{};
    drain(rig, right);
    for (int i = 0; i < 1'000; ++i) {
        rig.i2s.run_blocks(1);
        for (const auto &info : drain(rig, right)) {
            if (count++ != 0) {
                REQUIRE(info.first.value == last.first.value + 240);
                REQUIRE(info.at.us == last.at.us + 10'000);
            }
            last = info;
        }
    }
    CHECK(right);
    CHECK(count == 1'000);
    CHECK(last.at.us + 10'000 == rig.chip.time);
    const auto &counts = rig.duplex.capture().counts();
    CHECK(counts.missed + counts.overrun + counts.shorted + counts.failed == 0);
}

TEST_CASE("the other slot is never mistaken for the microphone") {
    Chip chip;
    mikrobi::board::I2cBus bus{chip};
    Es8388 codec{bus, 0x10};
    FakeI2s i2s{chip};
    Duplex duplex{i2s, codec, 1};
    REQUIRE(duplex.start().ok());
    i2s.run_blocks(1);
    Block block{};
    Captured info{};
    REQUIRE(duplex.read(block, info) == Status::ok);
    CHECK(std::all_of(block.begin(), block.end(), [](auto sample) { return sample == 32'767; }));
}

TEST_CASE("short and failed transfers have their own counters and are no success") {
    Rig rig;
    REQUIRE(rig.start());
    bool right = true;
    rig.i2s.run_blocks(1);
    const auto before = drain(rig, right).back().first.value;

    rig.i2s.shorted = 1;
    rig.i2s.run_blocks(2);
    auto got = drain(rig, right);
    REQUIRE(got.size() == 1);
    CHECK(got[0].first.value == before + 2 * 240); // The time of the short block has passed.
    CHECK(rig.duplex.capture().counts().shorted == 1);
    CHECK(rig.duplex.capture().counts().missed == 0);

    rig.i2s.broken = 1;
    rig.i2s.run_blocks(1);
    CHECK(drain(rig, right).empty());
    rig.i2s.run_blocks(1);
    got = drain(rig, right);
    REQUIRE(got.size() == 1);
    CHECK(got[0].first.value == before + 4 * 240);
    CHECK(rig.duplex.capture().counts().failed == 1);
    CHECK(rig.duplex.capture().counts().missed == 1); // Its samples are lost.
    CHECK(right);
}

TEST_CASE("missing notices keep position and time right, also over whole rounds") {
    for (const unsigned lost : {1U, 4U, 5U, 6U, 7U, 12U, 40U}) {
        CAPTURE(lost);
        Rig rig;
        REQUIRE(rig.start());
        bool right = true;
        rig.i2s.run_blocks(1);
        const auto before = drain(rig, right).back();
        const auto missed = rig.duplex.capture().counts().missed;
        rig.i2s.hidden = lost;
        rig.i2s.run_blocks(lost + 1);
        const auto got = drain(rig, right);
        REQUIRE(got.size() == 1);
        CHECK(got[0].first.value == before.first.value + (lost + 1) * 240);
        CHECK(got[0].at.us == before.at.us + (lost + 1) * 10'000);
        CHECK(rig.duplex.capture().counts().missed == missed + lost);
        CHECK(right);
    }
}

TEST_CASE("a notice that comes twice is no round of the ring") {
    for (const unsigned lost : {0U, 1U}) {
        CAPTURE(lost);
        Rig rig;
        rig.i2s.repeated = 100; // Also while the ring is learned.
        REQUIRE(rig.start());
        bool right = true;
        rig.i2s.run_blocks(1);
        const auto before = drain(rig, right).back();
        const auto counts = rig.duplex.capture().counts();
        rig.i2s.hidden = lost;
        rig.i2s.run_blocks(lost + 1);
        auto got = drain(rig, right);
        REQUIRE(got.size() == 1);
        CHECK(got[0].first.value == before.first.value + (lost + 1) * 240);
        CHECK(got[0].at.us == before.at.us + (lost + 1) * 10'000);
        CHECK(rig.duplex.capture().counts().missed == counts.missed + lost);
        CHECK(rig.duplex.capture().counts().failed == 0);
        rig.i2s.run_blocks(1);
        got = drain(rig, right);
        REQUIRE(got.size() == 1);
        CHECK(got[0].first.value == before.first.value + (lost + 2) * 240);
        CHECK(right);
    }
}

TEST_CASE("a lost round counts in full although the interrupt before it was late") {
    for (const unsigned lost : {5U, 6U, 7U, 12U}) {
        CAPTURE(lost);
        Rig rig;
        rig.i2s.delay = 9'000; // The clock of the ring starts late too.
        REQUIRE(rig.start());
        bool right = true;
        rig.i2s.run_blocks(1);
        const auto before = drain(rig, right).back();
        rig.i2s.delay = 0;
        rig.i2s.hidden = lost;
        rig.i2s.run_blocks(lost + 1);
        const auto got = drain(rig, right);
        REQUIRE(got.size() == 1);
        CHECK(got[0].first.value == before.first.value + (lost + 1) * 240);
        CHECK(right);
    }
}

TEST_CASE("a late interrupt hardly moves the time of a sample") {
    Rig rig;
    REQUIRE(rig.start());
    bool right = true;
    rig.i2s.run_blocks(1);
    const auto before = drain(rig, right).back();
    rig.i2s.delay = 9'000;
    rig.i2s.run_blocks(1);
    CHECK(drain(rig, right).back().at.us == before.at.us + 10'000 + 100);
    rig.i2s.delay = 0;
    rig.i2s.run_blocks(1);
    CHECK(drain(rig, right).back().at.us == before.at.us + 20'000);
    CHECK(rig.duplex.capture().counts().missed == 0);
}

TEST_CASE("a reader that is held up loses old blocks and never gets overwritten ones") {
    Rig rig;
    REQUIRE(rig.start());
    bool right = true;
    rig.i2s.run_blocks(1);
    const auto before = drain(rig, right).back().first.value;
    rig.i2s.run_blocks(4);
    CHECK(drain(rig, right).size() == 4); // Four blocks wait safely.
    rig.i2s.run_blocks(6);
    const auto got = drain(rig, right);
    REQUIRE(got.size() == 4);
    CHECK(got[0].first.value == before + 7 * 240);
    CHECK(rig.duplex.capture().counts().overrun == 2);

    // Much longer than the queue of notices.
    rig.i2s.run_blocks(100);
    CHECK(drain(rig, right).empty());
    rig.i2s.run_blocks(1);
    const auto after = drain(rig, right);
    REQUIRE(after.size() == 1);
    CHECK(after[0].first.value == before + 111 * 240);
    CHECK(right);
    const auto &counts = rig.duplex.capture().counts();
    CHECK(counts.overrun + counts.missed == 2 + 100);
    CHECK(rig.duplex.stalls() == 0);
}

TEST_CASE("a copy that the DMA overtakes is dropped") {
    Rig rig;
    REQUIRE(rig.start());
    bool right = true;
    drain(rig, right);
    rig.i2s.run_blocks(1);
    const auto overrun = rig.duplex.capture().counts().overrun;
    rig.i2s.read_cost = 25'000; // The first look is in time, the second is not.
    Block block{};
    Captured info{};
    rig.duplex.read(block, info);
    CHECK(rig.duplex.capture().counts().overrun > overrun);
}

TEST_CASE("learning starts again when a notice is missing in the first round") {
    std::array<std::array<std::int16_t, block_samples>, ring_blocks> buffers{};
    Ring ring;
    std::uint64_t time = 10'000;
    const auto feed = [&](unsigned slot) {
        time += 10'000;
        return ring.advance({buffers[slot].data(), block_bytes, {time}});
    };
    for (const unsigned slot : {0U, 1U, 3U, 4U, 5U, 0U}) {
        CHECK(feed(slot) == Ring::Result::learning);
        CHECK(!ring.ready());
    }
    for (const unsigned slot : {1U, 2U, 3U, 4U, 5U}) {
        feed(slot);
    }
    CHECK(!ring.ready());
    feed(0);
    REQUIRE(ring.ready());
    CHECK(ring.completed() == 0);
    CHECK(feed(1) == Ring::Result::done);
    CHECK(ring.completed() == 1);
    CHECK(ring.buffer(1) == buffers[2].data());
    std::int16_t foreign{};
    CHECK(ring.advance({&foreign, block_bytes, {time}}) == Ring::Result::failed);
    CHECK(ring.completed() == 1);
}

TEST_CASE("learning ignores a notice that comes twice, at each place of the round") {
    std::array<std::array<std::int16_t, block_samples>, ring_blocks> buffers{};
    for (unsigned twice = 0; twice <= ring_blocks; ++twice) {
        CAPTURE(twice);
        Ring ring;
        for (unsigned i = 0; i <= ring_blocks; ++i) {
            const Notice notice{buffers[i % ring_blocks].data(), block_bytes, {(i + 1) * 10'000}};
            ring.advance(notice);
            if (i == twice) {
                ring.advance({notice.buffer, block_bytes, {notice.at.us + 5}});
            }
        }
        REQUIRE(ring.ready());
        CHECK(ring.completed() == 0);
        CHECK(ring.buffer(0) == buffers[1].data());
    }
}

TEST_CASE("notices pass from one thread to another in order and whole") {
    Notices notices;
    constexpr std::uint32_t total = 50'000;
    std::thread interrupt{[&notices] {
        for (std::uint32_t i = 1; i <= total; ++i) {
            notices.push({nullptr, i, {i}});
        }
        for (Notice end{nullptr, 0, {0}};;) { // Until the reader has seen the end.
            notices.push(end);
            if (end.at.us++ > 1'000'000) {
                break;
            }
        }
    }};
    std::uint32_t last{};
    bool right = true;
    for (Notice notice{};;) {
        if (notices.pop(notice)) {
            if (notice.bytes == 0) {
                break;
            }
            right = right && notice.bytes > last && notice.at.us == notice.bytes;
            last = notice.bytes;
        }
    }
    interrupt.join();
    CHECK(right);
    CHECK(last > 0);
}
