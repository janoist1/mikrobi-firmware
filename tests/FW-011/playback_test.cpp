#include <doctest.h>

#include "allocation.hpp"
#include "fakes.hpp"

namespace {
using namespace mikrobi::test;

// Where the first sample of a block came out.
std::size_t find(const std::vector<std::int16_t> &heard, std::int16_t sample) {
    return static_cast<std::size_t>(std::find(heard.begin(), heard.end(), sample) - heard.begin());
}

bool follows(const std::vector<std::int16_t> &heard, std::size_t at, const Block &block,
             std::size_t frames = block_frames) {
    return at + frames <= heard.size() &&
           std::equal(block.begin(), block.begin() + static_cast<std::ptrdiff_t>(frames),
                      heard.begin() + static_cast<std::ptrdiff_t>(at));
}

Status write(Rig &rig, const Block &block, std::uint32_t frames = block_frames) {
    return rig.duplex.write(block.data(), frames);
}
void step(Rig &rig, unsigned blocks = 1) {
    rig.i2s.run_blocks(blocks);
    rig.duplex.poll();
}
} // namespace

TEST_CASE("blocks come out once, in order, without a gap, and count as played after that") {
    Rig rig;
    REQUIRE(rig.start());
    REQUIRE(write(rig, tone(1'000)) == Status::ok);
    REQUIRE(write(rig, tone(2'000)) == Status::ok);
    CHECK(rig.duplex.playback().queued() >= 480);
    CHECK(!rig.duplex.take());
    unsigned results{};
    for (std::int16_t i = 3; i < 60; ++i) {
        step(rig);
        while (const auto played = rig.duplex.take()) {
            CHECK(played->status == Status::ok);
            CHECK(played->rendered == 240);
            ++results;
            const auto end = find(rig.heard(), static_cast<std::int16_t>(1'000 * results)) + 240;
            CHECK(rig.duplex.playback().sent() >= end);
        }
        if (i <= 25) {
            REQUIRE(write(rig, tone(static_cast<std::int16_t>(1'000 * i))) == Status::ok);
        }
        if (i == 25) {
            rig.duplex.seal();
        }
    }
    CHECK(results == 25);
    const auto heard = rig.heard();
    const auto begin = find(heard, 1'000);
    for (std::int16_t i = 1; i <= 25; ++i) {
        CHECK(follows(heard, begin + (static_cast<std::size_t>(i) - 1) * 240,
                      tone(static_cast<std::int16_t>(1'000 * i))));
    }
    CHECK(silent(heard, 0, begin));
    CHECK(silent(heard, begin + 25 * 240, heard.size()));
    CHECK(!rig.i2s.slots_differ);
    CHECK(rig.duplex.playback().idle());
    CHECK(rig.duplex.playback().queued() == 0);
    const auto &counts = rig.duplex.playback().counts();
    CHECK(counts.underruns + counts.silence + counts.late + counts.missed == 0);
}

TEST_CASE("the ring takes four blocks ahead and refuses more until one is sent") {
    Rig rig;
    REQUIRE(rig.start());
    for (int i = 0; i < 4; ++i) {
        REQUIRE(write(rig, tone(1'000)) == Status::ok);
    }
    CHECK(write(rig, tone(1'000)) == Status::busy);
    CHECK(rig.duplex.playback().queued() == 5 * 240); // With the block that is on its way.
    step(rig);
    CHECK(write(rig, tone(1'000)) == Status::ok);
    CHECK(write(rig, tone(1'000)) == Status::busy);
}

TEST_CASE("a short last block ends in silence and drains") {
    Rig rig;
    REQUIRE(rig.start());
    REQUIRE(write(rig, tone(1'000)) == Status::ok);
    REQUIRE(write(rig, tone(5'000), 100) == Status::ok);
    rig.duplex.seal();
    CHECK(!rig.duplex.playback().idle());
    step(rig, 2);
    REQUIRE(rig.duplex.take());
    CHECK(!rig.duplex.take());
    CHECK(!rig.duplex.playback().idle());
    step(rig);
    const auto played = rig.duplex.take();
    REQUIRE(played);
    CHECK(played->status == Status::ok);
    CHECK(played->rendered == 100);
    CHECK(rig.duplex.playback().idle());
    step(rig, 10);
    const auto heard = rig.heard();
    const auto at = find(heard, 5'000);
    CHECK(follows(heard, at, tone(5'000), 100));
    CHECK(silent(heard, at + 100, heard.size()));
    CHECK(rig.duplex.playback().counts().underruns == 0);
}

TEST_CASE("an underrun plays silence, not old sound, and is counted once") {
    Rig rig;
    REQUIRE(rig.start());
    REQUIRE(write(rig, tone(1'000)) == Status::ok);
    step(rig, 9); // More than a whole round.
    CHECK(rig.duplex.playback().counts().underruns == 1);
    step(rig, 2);
    CHECK(rig.duplex.playback().counts().underruns == 1);
    REQUIRE(write(rig, tone(5'000)) == Status::ok);
    rig.duplex.seal();
    step(rig, 9);
    const auto heard = rig.heard();
    const auto first = find(heard, 1'000);
    const auto second = find(heard, 5'000);
    CHECK(silent(heard, first + 240, second));
    CHECK(silent(heard, second + 240, heard.size()));
    CHECK(rig.duplex.playback().counts().underruns == 1);
    CHECK(rig.duplex.playback().counts().silence == second - first - 240);
}

TEST_CASE("a gap that is over before anyone looks is still an underrun") {
    Rig rig;
    REQUIRE(rig.start());
    REQUIRE(write(rig, tone(1'000)) == Status::ok);
    // Too late for the next block, although the last one is not finished yet.
    rig.i2s.run_blocks(1);
    rig.duplex.poll();
    rig.i2s.run_to(rig.chip.time + 9'000);
    REQUIRE(write(rig, tone(5'000)) == Status::ok);
    CHECK(rig.duplex.playback().counts().underruns == 1);
    CHECK(rig.duplex.playback().counts().silence == 240);
}

TEST_CASE("sound does not come back when the interrupt missed descriptors") {
    Rig rig;
    REQUIRE(rig.start());
    for (int i = 0; i < 4; ++i) {
        REQUIRE(write(rig, tone(1'000)) == Status::ok);
    }
    rig.duplex.seal();
    rig.i2s.hidden = 4; // Nobody clears these buffers.
    step(rig, 5);
    CHECK(rig.duplex.playback().counts().missed == 4);
    CHECK(rig.duplex.playback().sent() >= 4 * 240);
    step(rig, 12);
    const auto heard = rig.heard();
    CHECK(std::count(heard.begin(), heard.end(), std::int16_t{1'000}) == 4);
    unsigned results{};
    while (rig.duplex.take()) {
        ++results;
    }
    CHECK(results == 4);
}

TEST_CASE("a copy that the DMA overtakes is an error and never sounds twice") {
    Rig rig;
    REQUIRE(rig.start());
    rig.i2s.read_cost = 25'000;
    CHECK(write(rig, tone(1'000)) == Status::io_error);
    rig.i2s.read_cost = 0;
    CHECK(rig.duplex.playback().counts().late == 1);
    CHECK(!rig.duplex.take());
    rig.duplex.seal();
    step(rig, 12);
    const auto &heard = rig.i2s.heard;
    CHECK(std::count(heard.begin(), heard.end(), std::int16_t{1'000}) <= 1);
}

TEST_CASE("a copy that ends when the DMA already reads ahead is an error") {
    for (const std::uint32_t cost : {500U, 900U}) { // It ends 1.6 or 1.2 ms before.
        CAPTURE(cost);
        Rig rig;
        REQUIRE(rig.start());
        rig.i2s.run_blocks(1);
        rig.duplex.poll();
        rig.i2s.run_to(rig.chip.time + 7'900 - cost);
        rig.i2s.read_cost = cost;
        const auto status = write(rig, tone(1'000));
        rig.i2s.read_cost = 0;
        CHECK(status == (cost == 500 ? Status::ok : Status::io_error));
        CHECK(rig.duplex.playback().counts().late == (cost == 500 ? 0 : 1));
    }
}

TEST_CASE("a notice that comes twice plays nothing and does not move the position") {
    for (const unsigned lost : {0U, 1U}) { // The SDK reports the later of two blocks twice.
        CAPTURE(lost);
        Rig rig;
        REQUIRE(rig.start());
        for (std::int16_t i = 1; i <= 4; ++i) {
            REQUIRE(write(rig, tone(static_cast<std::int16_t>(1'000 * i))) == Status::ok);
        }
        const auto sent = rig.duplex.playback().sent();
        rig.i2s.hidden = lost;
        rig.i2s.repeated = 1;
        step(rig, lost + 1);
        CHECK(rig.duplex.playback().sent() == sent + (lost + 1) * 240);
        CHECK(rig.duplex.playback().counts().missed == lost);
        CHECK(rig.duplex.playback().counts().failed == 0);
        rig.duplex.cancel();
        step(rig, 10);
        std::uint32_t rendered{};
        while (const auto played = rig.duplex.take()) {
            rendered += played->rendered;
        }
        const auto heard = rig.heard();
        CHECK(rendered ==
              static_cast<std::uint32_t>(std::count_if(heard.begin(), heard.end(),
                                                       [](auto sample) { return sample != 0; })));
        CHECK(rendered == (lost + 1) * 240);
    }
}

TEST_CASE("cancel is silent within 12 ms and tells what was sent") {
    for (std::uint64_t phase = 0; phase < 10'000; phase += 500) {
        CAPTURE(phase);
        Rig rig;
        REQUIRE(rig.start());
        for (std::int16_t i = 1; i <= 4; ++i) {
            REQUIRE(write(rig, tone(static_cast<std::int16_t>(1'000 * i))) == Status::ok);
        }
        step(rig, 2); // The first block is on its way.
        rig.i2s.run_to(rig.chip.time + phase);
        const auto frame = rig.heard().size() - 240 + phase * 24 / 1'000;
        rig.duplex.cancel();
        const auto before = rig.duplex.playback().queued();
        CHECK(before <= 480);
        CHECK(!rig.duplex.playback().idle());
        step(rig, 10);
        const auto heard = rig.heard();
        CHECK(silent(heard, frame + 12 * 24, heard.size()));

        std::uint32_t rendered{};
        for (int i = 0; i < 4; ++i) {
            const auto played = rig.duplex.take();
            REQUIRE(played);
            CHECK(played->status == (played->rendered == 240 ? Status::ok : Status::cancelled));
            rendered += played->rendered;
        }
        CHECK(rendered ==
              static_cast<std::uint32_t>(std::count_if(heard.begin(), heard.end(),
                                                       [](auto sample) { return sample != 0; })));
        CHECK(rig.duplex.playback().idle());
        CHECK(rig.duplex.playback().counts().late == 0);

        rig.duplex.cancel(); // Again, without effect.
        REQUIRE(write(rig, tone(9'000)) == Status::ok);
        rig.duplex.seal();
        step(rig, 4);
        CHECK(follows(rig.heard(), find(rig.heard(), 9'000), tone(9'000)));
        CHECK(rig.duplex.playback().counts().underruns == 0);
    }
}

TEST_CASE("wrong writes change nothing") {
    Rig rig;
    const auto block = tone(1);
    CHECK(write(rig, block) == Status::unavailable);
    REQUIRE(rig.start());
    CHECK(rig.duplex.write(nullptr, 240) == Status::invalid);
    CHECK(write(rig, block, 0) == Status::invalid);
    CHECK(rig.duplex.write(block.data(), 241) == Status::invalid);
    CHECK(rig.duplex.playback().idle());
}

TEST_CASE("short and failed notices of the speaker have their own counters") {
    Rig rig;
    REQUIRE(rig.start());
    rig.i2s.shorted = 1;
    step(rig);
    CHECK(rig.duplex.playback().counts().shorted == 1);
    rig.i2s.broken = 1;
    step(rig);
    CHECK(rig.duplex.playback().counts().failed == 1);
    step(rig);
    CHECK(rig.duplex.playback().counts().missed == 1);
}

TEST_CASE("the running driver allocates nothing") {
    Rig rig;
    REQUIRE(rig.start());
    rig.i2s.heard.reserve(1'000'000);
    const auto block = tone(100);
    Block in{};
    Captured info{};
    const auto before = allocation_count();
    for (int i = 0; i < 500; ++i) {
        rig.i2s.wait(block_us);
        rig.duplex.poll();
        while (rig.duplex.read(in, info) == Status::ok) {
        }
        while (rig.duplex.take()) {
        }
        while (rig.duplex.write(block.data(), 240) == Status::ok) {
        }
        if (i % 50 == 49) {
            rig.duplex.cancel();
        }
    }
    CHECK(allocation_count() == before);
    CHECK(rig.duplex.capture().counts().blocks > 490);
}
