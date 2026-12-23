#include "rig.hpp"

#include <doctest.h>

#include <cstdint>

// FW-076. The network and the device each have their own clock.
namespace {
using namespace mikrobi;
using namespace mikrobi::audio;
using namespace mikrobi::test;
using hal::Status;

// A later stream of a session in which jitter has raised the prime to five packets.
void raise_prime(Host &r) {
    for (unsigned i = 0; i < 6; ++i) {
        r.push(1);
        r.tick(50000);
        for (unsigned j = 0; j < 4; ++j) {
            r.tick(0);
        }
    }
    r.stop();
    r.open(second);
    REQUIRE(r.player.prime_packets() == 5);
}

// Speech that reached the sink, without the silence of the port.
std::uint64_t heard(const Host &r) {
    return r.output.sink.frames_seen - r.output.port.counts().silence_frames;
}

void wait(Host &r, unsigned ms) {
    for (unsigned i = 0; i < ms / 10; ++i) {
        r.tick();
    }
}
} // namespace

TEST_CASE("a pause of the network at any packet costs time and no sample") {
    for (const unsigned at : {1U, 2U, 4U, 5U, 20U}) {
        for (const unsigned ms : {500U, 1200U, 3000U, 9990U}) {
            for (const bool raised : {false, true}) {
                CAPTURE(at);
                CAPTURE(ms);
                CAPTURE(raised);
                Host r;
                if (raised) {
                    raise_prime(r);
                }
                const auto before = heard(r);
                for (unsigned i = 0; i < 40; ++i) {
                    REQUIRE(r.send(i == 39) == Status::ok);
                    wait(r, i + 1 == at ? ms : 20);
                    if (i + 1 == at) {
                        // What had arrived does not wait for the rest.
                        CHECK(heard(r) - before == at * r.frame);
                    }
                }
                r.end(7);
                wait(r, 200);
                CHECK(heard(r) - before == 40 * r.frame - 7);
                CHECK(r.take(true).played == 40 * r.frame - 7);
            }
        }
    }
}

TEST_CASE("a prime holds media for a short time only") {
    Host r;
    raise_prime(r);
    const auto before = r.output.port.counts().accepted;
    r.push(1);
    r.tick(100000);
    r.push(1); // Extends nothing.
    r.tick(Playout::prime_hold_us - 100001);
    CHECK(r.output.port.counts().accepted == before);
    r.tick(1);
    CHECK(r.output.port.counts().accepted == before + 4);
    r.stop();
}

TEST_CASE("the network has its limit from the last packet to the next or the end") {
    for (const bool padded : {false, true}) {
        for (const bool late : {false, true}) {
            CAPTURE(padded);
            CAPTURE(late);
            Host r;
            r.push(1);
            wait(r, 5000);
            REQUIRE(r.send(padded) == Status::ok);
            wait(r, 9990);
            r.tick(9999);
            if (late) {
                ++r.clock.time;
                CHECK(r.player.poll() == Status::timed_out);
                REQUIRE(r.player.cancelled(first));
                CHECK(r.player.cancelled(first)->played == (padded ? 480 : 960));
            } else {
                r.end(padded ? 7 : 0);
                wait(r, 50);
                CHECK(r.take(true).played == (padded ? 953 : 960));
            }
        }
    }
}

TEST_CASE("a dead device is found in a second whatever the network does") {
    Fake r;
    std::uint64_t given = 0;
    SUBCASE("while the network is silent") {
        r.push(2);
        r.tick(0);
    }
    SUBCASE("after a pause") {
        r.output.release = true;
        r.push(2);
        for (unsigned i = 0; i < 300; ++i) {
            r.tick();
        }
        REQUIRE(r.output.size == 0);
        r.output.release = false;
        r.push(2);
        r.tick(0);
        given = r.clock.time;
    }
    SUBCASE("while packets keep coming") {
        r.push(2);
        r.tick(0);
        for (unsigned i = 0; i < 9; ++i) {
            r.tick(100000);
            r.push(1);
        }
    }
    SUBCASE("at a late end, with a port that refuses") {
        r.output.limit = 0;
        REQUIRE(r.send(true) == Status::ok);
        r.tick(5000000);
        r.end(7);
        given = r.clock.time;
    }
    r.tick(static_cast<unsigned>(given + 999999 - r.clock.time));
    ++r.clock.time;
    CHECK(r.player.poll() == Status::timed_out);
    r.output.release = true;
    r.reclaim();
}

TEST_CASE("a cancel in a pause mutes at once and keeps the exact count") {
    Host r;
    raise_prime(r);
    for (const unsigned ms : {100U, 1200U}) { // Held for the prime, and long dry.
        CAPTURE(ms);
        const auto before = heard(r);
        r.push(1);
        wait(r, ms);
        const auto played = heard(r) - before;
        CHECK(played == (ms == 100 ? 0 : r.frame));
        r.stop();
        REQUIRE(r.player.cancelled(r.stream));
        CHECK(r.player.cancelled(r.stream)->played == played);
        CHECK(heard(r) - before == played);
        CHECK(r.send() == Status::stale); // The rest of the old stream comes too late.
        r.open({{r.stream.generation.value + 1}, r.stream.id + 2});
    }
    r.stop();
}
