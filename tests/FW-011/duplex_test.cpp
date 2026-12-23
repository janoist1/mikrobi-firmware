#include <doctest.h>

#include "fakes.hpp"

namespace {
using namespace mikrobi::test;
using Log = std::vector<std::string>;
} // namespace

TEST_CASE("the output is muted until blocks flow in both directions") {
    Rig rig;
    REQUIRE(rig.start());
    CHECK(rig.i2s.log == Log{"open", "mute", "codec on", "start", "unmute"});
    CHECK(rig.i2s.blocks >= ring_blocks + 1);
    CHECK(rig.duplex.start().status == Status::busy);
    rig.duplex.stop();
    CHECK(rig.i2s.log ==
          Log{"open", "mute", "codec on", "start", "unmute", "mute", "codec off", "stop", "close"});
    rig.duplex.stop(); // Nothing left to stop.
    CHECK(rig.i2s.log.size() == 9);
}

TEST_CASE("the driver waits for a codec that answers late") {
    Rig rig;
    rig.chip.answers_at = rig.chip.time + 120'000;
    REQUIRE(rig.start());
    CHECK(rig.chip.probes > 5);
}

TEST_CASE("a missing and a silent codec end the start after a bounded time") {
    for (const auto absent : {Status::io_error, Status::timed_out}) {
        Rig rig;
        rig.chip.absent = absent;
        rig.chip.answers_at = UINT64_MAX;
        const auto begin = rig.chip.time;
        const auto outcome = rig.duplex.start();
        CHECK(outcome.step == Step::codec_probe);
        CHECK(outcome.status == absent);
        CHECK(rig.chip.time - begin >= 300'000);
        CHECK(rig.chip.time - begin <= 340'000);
        CHECK(rig.i2s.log == Log{"open", "close"});
        CHECK(rig.chip.writes.empty());
    }
}

TEST_CASE("each failed step is named, undone in reverse order, and may be repeated") {
    Rig rig;
    rig.i2s.open_result = Status::no_space;
    auto outcome = rig.duplex.start();
    CHECK(outcome.step == Step::i2s_open);
    CHECK(outcome.status == Status::no_space);
    CHECK(rig.i2s.log == Log{"open"});
    rig.i2s.open_result = Status::ok;

    rig.i2s.log.clear();
    rig.i2s.start_result = Status::io_error;
    outcome = rig.duplex.start();
    CHECK(outcome.step == Step::i2s_start);
    CHECK(rig.i2s.log == Log{"open", "mute", "codec on", "start", "mute", "codec off", "close"});
    rig.i2s.start_result = Status::ok;

    for (const bool microphone : {true, false}) {
        rig.i2s.log.clear();
        (microphone ? rig.i2s.rx_dead : rig.i2s.tx_dead) = true;
        const auto begin = rig.chip.time;
        outcome = rig.duplex.start();
        CHECK(outcome.step == Step::first_blocks);
        CHECK(outcome.status == Status::timed_out);
        CHECK(rig.chip.time - begin < 400'000);
        CHECK(rig.i2s.log ==
              Log{"open", "mute", "codec on", "start", "mute", "codec off", "stop", "close"});
        rig.i2s.rx_dead = rig.i2s.tx_dead = false;
    }
    CHECK(rig.duplex.poll() == Status::unavailable);
    CHECK(rig.start());
}

TEST_CASE("a codec that fails half way is muted and powered down as far as it still listens") {
    Rig whole;
    REQUIRE(whole.start());
    const auto writes = static_cast<int>(whole.chip.writes.size());
    for (int i = 0; i < writes; ++i) {
        CAPTURE(i);
        Rig rig;
        rig.chip.fail_write = i;
        const auto outcome = rig.duplex.start();
        CHECK(outcome.step == (i == writes - 1 ? Step::unmute : Step::codec_setup));
        CHECK(outcome.status == Status::io_error);
        CHECK(static_cast<int>(rig.chip.writes.size()) == i + 1 + 5);
        CHECK(rig.i2s.log.back() == "close");
        rig.chip.fail_write = -1;
        CHECK(rig.start());
    }
}

TEST_CASE("a transfer that stands still is an error, ends all writes, and a restart helps") {
    for (const bool microphone : {true, false}) {
        CAPTURE(microphone);
        Rig rig;
        REQUIRE(rig.start());
        const auto block = tone(1'000);
        for (int i = 0; i < 3; ++i) {
            REQUIRE(rig.duplex.write(block.data(), 240) == Status::ok);
        }
        rig.i2s.run_blocks(2);
        rig.duplex.poll();
        (microphone ? rig.i2s.rx_dead : rig.i2s.tx_dead) = true;
        Block in{};
        Captured info{};
        auto status = Status::ok;
        int blocks = 0;
        while (status != Status::io_error && blocks < 20) {
            rig.i2s.wait(block_us);
            ++blocks;
            status = rig.duplex.poll();
            while (status == Status::ok) {
                status = rig.duplex.read(in, info);
            }
        }
        CHECK(blocks >= 6);
        CHECK(blocks <= 9);
        CHECK(rig.duplex.stalls() == 1);
        CHECK(rig.duplex.write(block.data(), 240) == Status::io_error);
        CHECK(rig.duplex.read(in, info) == Status::io_error);
        CHECK(rig.duplex.poll() == Status::io_error);
        CHECK(rig.duplex.stalls() == 1);
        for (int i = 0; i < 3; ++i) {
            const auto played = rig.duplex.take();
            REQUIRE(played);
            if (!microphone) {
                CHECK(played->status == (i == 0 ? played->status : Status::io_error));
                CHECK((played->rendered == 240) == (played->status == Status::ok));
            }
        }
        rig.duplex.stop();
        rig.i2s.rx_dead = rig.i2s.tx_dead = false;
        REQUIRE(rig.start());
        rig.i2s.run_blocks(1);
        CHECK(rig.duplex.read(in, info) == Status::ok);
    }
}

TEST_CASE("a stop ends open writes with an error and asks for their results first") {
    Rig rig;
    REQUIRE(rig.start());
    const auto block = tone(1'000);
    REQUIRE(rig.duplex.write(block.data(), 240) == Status::ok);
    rig.duplex.stop();
    CHECK(rig.duplex.start().status == Status::busy);
    const auto played = rig.duplex.take();
    REQUIRE(played);
    CHECK(played->status == Status::io_error);
    CHECK(played->rendered == 0);
    REQUIRE(rig.start());
    rig.i2s.run_blocks(12);
    CHECK(silent(rig.i2s.heard, 0, rig.i2s.heard.size()));
}

TEST_CASE("a stop does not need the codec or the bus") {
    for (const auto absent : {Status::unavailable, Status::timed_out, Status::io_error}) {
        Rig rig;
        REQUIRE(rig.start());
        rig.i2s.log.clear();
        rig.chip.absent = absent;
        rig.chip.answers_at = UINT64_MAX;
        const auto begin = rig.chip.time;
        rig.duplex.stop();
        CHECK(rig.i2s.log == Log{"stop", "close"});
        CHECK(rig.chip.time - begin <= 100'000);
        CHECK(rig.duplex.poll() == Status::unavailable);
        rig.chip.answers_at = 0;
        CHECK(rig.start());
    }
}

TEST_CASE("a task that was held up sees losses and no stall") {
    Rig rig;
    REQUIRE(rig.start());
    rig.i2s.run_blocks(50);
    CHECK(rig.duplex.poll() == Status::ok);
    Block in{};
    Captured info{};
    CHECK(rig.duplex.read(in, info) == Status::busy);
    CHECK(rig.duplex.stalls() == 0);
    rig.i2s.run_blocks(1);
    CHECK(rig.duplex.poll() == Status::ok);
    CHECK(rig.duplex.read(in, info) == Status::ok);
}
