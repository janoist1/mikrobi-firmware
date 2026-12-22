#include <doctest.h>

#include "allocation.hpp"
#include "network_fixture.hpp"

using namespace mikrobi::test;

namespace {

// Run until the client has verified the certificates, but not finished the handshake. The first
// reading of UTC precedes the connection, all later ones verify certificates.
void step_to_verification(Link &link, int reads) {
    for (int turn = 0; turn < 2'000 && link.utc.reads <= reads + 1; ++turn) {
        link.net.poll();
        if (link.utc.reads <= reads + 1) {
            link.peer.step();
            link.net.wait(2);
        }
    }
    REQUIRE(link.utc.reads > reads + 1);
}

} // namespace

TEST_CASE("certificate dates count at the moment they are verified") {
    TestPki pki(14);
    Link link(pki);
    const auto lose_time = [&link](bool known) {
        known ? link.wall.set({kJuly2026 + kYearUs}) : link.wall.set_unknown();
    };
    for (const auto known : {true, false}) {
        CAPTURE(known);
        const auto expected = known ? Status::verification_failed : Status::clock_unknown;
        const std::uint64_t generation = known ? 1 : 3;
        // Before the peer has sent its certificate.
        link.wall.set({kJuly2026});
        link.peer.silent = true;
        const auto before = link.connects.count();
        REQUIRE(link.submit_connect(generation) == Status::ok);
        const auto accepted = link.peer.accepted();
        REQUIRE(link.drive([&] { return link.peer.accepted() > accepted; }));
        lose_time(known);
        link.peer.silent = false;
        REQUIRE(link.drive([&] { return link.connects.count() > before; }));
        CHECK(link.connects.status(before) == expected);

        // After the client verified it, while the last message of the peer is outstanding.
        link.wall.set({kJuly2026});
        REQUIRE(link.submit_connect(generation + 1) == Status::ok);
        const auto reads = link.utc.reads;
        step_to_verification(link, reads);
        REQUIRE(link.connects.count() == before + 1); // The peer still has to answer.
        lose_time(known);
        REQUIRE(link.drive([&] { return link.connects.count() == before + 2; }));
        CHECK(link.connects.status(before + 1) == expected);
        CHECK(link.net.send(request(generation + 1, 2), link.pool.buffer(0),
                            link.sends.receiver()) == Status::disconnected);
    }
}

TEST_CASE("a transfer whose deadline passes during the same poll is not started") {
    TestPki pki(15);
    Link link(pki);
    link.open(1);
    fill(link.pool, link.pool.buffer(0), "one");
    fill(link.pool, link.pool.buffer(1), "two");
    REQUIRE(link.net.send(request(1, 2), slot(link.pool, 0, 3), link.sends.receiver()) ==
            Status::ok);
    // Due one microsecond after the poll begins.
    const auto now = link.clock.now().us;
    REQUIRE(link.net.send(request(1, 3, now + 1), slot(link.pool, 1, 3), link.sends.receiver()) ==
            Status::ok);
    link.clock.tick(1);
    link.net.poll();
    link.clock.tick(0);
    REQUIRE(link.sends.count() == 2);
    CHECK(link.sends.status(0) == Status::ok);
    CHECK(link.sends.status(1) == Status::timed_out);
    CHECK(link.sends.all[1].bytes == 0);
    REQUIRE(link.drive([&] { return !link.peer.received.empty(); }));
    CHECK(link.peer.received == "one");
}

TEST_CASE("a transfer that completes late times out with its bytes and keeps the stream") {
    TestPki pki(16);
    Link link(pki);
    link.open(1);
    // One more microsecond each time: not started, then late, then in time.
    std::string expected;
    std::vector<std::size_t> late;
    std::uint64_t sequence = 2;
    for (std::uint64_t allowance = 1; allowance < 20; ++allowance) {
        const auto message = std::string(1, static_cast<char>('a' + allowance));
        fill(link.pool, link.pool.buffer(0), message);
        const auto due = link.clock.now().us + allowance;
        REQUIRE(link.net.send(request(1, sequence++, due), slot(link.pool, 0, 1),
                              link.sends.receiver()) == Status::ok);
        link.clock.tick(1);
        link.net.poll();
        link.clock.tick(0);
        const auto &event = link.sends.all.back();
        REQUIRE(link.sends.count() == allowance);
        expected += event.bytes == 1 ? message : "";
        if (event.result.status == Status::ok) {
            break;
        }
        REQUIRE(event.result.status == Status::timed_out);
        late.push_back(event.bytes);
    }
    CHECK(link.sends.all.back().result.status == Status::ok);
    REQUIRE(late.size() >= 2);
    CHECK(late.front() == 0);
    CHECK(late.back() == 1);
    REQUIRE(link.drive([&] { return link.peer.received.size() >= expected.size(); }));
    CHECK(link.peer.received == expected);
}

TEST_CASE("a handshake that completes after its deadline leaves no stream") {
    TestPki pki(18);
    Link link(pki);
    for (const std::uint64_t generation : {1U, 2U}) {
        const auto late = generation == 1;
        const auto reads = link.utc.reads;
        const auto due = link.clock.now().us + 100;
        REQUIRE(link.submit_connect(generation, "robot.test", due) == Status::ok);
        step_to_verification(link, reads);
        // The check of the dates right before the stream opens takes this long.
        link.utc.on_read = [&] { link.clock.advance(late ? 100 : 99); };
        REQUIRE(link.drive([&] { return link.connects.count() == generation; }));
        link.utc.on_read = nullptr;
        CHECK(link.connects.status(generation - 1) == (late ? Status::timed_out : Status::ok));
        CHECK(link.net.send(request(generation, 2), slot(link.pool, 0, 1), link.sends.receiver()) ==
              (late ? Status::disconnected : Status::ok));
    }
    link.net.cancel({2});
    link.net.poll();
}

TEST_CASE("the network counts as occupied until its old work has returned") {
    TestPki pki(19);
    Link link(pki);
    SUBCASE("cancelled connect") {
        REQUIRE(link.submit_connect(1) == Status::ok);
        link.net.cancel({1});
    }
    SUBCASE("cancelled receive") {
        link.open(1);
        REQUIRE(link.net.receive(request(1, 2), link.pool.buffer(0), link.receives.receiver()) ==
                Status::ok);
        link.net.cancel({1});
    }
    SUBCASE("aborted send") {
        link.open(1);
        REQUIRE(link.net.send(request(1, 2), link.pool.buffer(0), link.sends.receiver()) ==
                Status::ok);
        REQUIRE(link.net.abort(request(2, 1), {1}, link.aborts.receiver()) == Status::ok);
    }
    const auto count = [&link] {
        return link.connects.count() + link.receives.count() + link.sends.count();
    };
    const auto returned = count();
    CHECK(link.submit_connect(3) == Status::busy);
    link.net.poll();
    REQUIRE(count() == returned + 1);
    link.open(3);
}

TEST_CASE("an abort whose drain ends late times out") {
    TestPki pki(20);
    Link link(pki);
    link.open(1);
    for (const std::uint64_t generation : {1U, 3U}) {
        const auto late = generation == 1;
        if (!late) {
            link.open(generation);
        }
        const auto due = link.clock.now().us + 100;
        struct Slow {
            TickingClock &clock;
            std::uint64_t cost_us;
        } slow{link.clock, late ? 100U : 99U};
        const mikrobi::hal::Receiver<mikrobi::hal::BufferCompletion> receiver{
            &slow, [](void *context, const mikrobi::hal::BufferCompletion &) noexcept {
                const auto &self = *static_cast<Slow *>(context);
                self.clock.advance(self.cost_us);
            }};
        REQUIRE(link.net.receive(request(generation, 2), link.pool.buffer(0), receiver) ==
                Status::ok);
        REQUIRE(link.net.abort(request(generation + 1, 1, due), {generation},
                               link.aborts.receiver()) == Status::ok);
        link.net.poll();
        CHECK(link.aborts.all.back().status == (late ? Status::timed_out : Status::ok));
    }
}

TEST_CASE("a connect without memory for its stream fails without ending the process") {
    if (!kReplacesNew) {
        MESSAGE("not measured with this sanitizer runtime");
        return;
    }
    TestPki pki(21);
    Link link(pki);
    link.connects.all.reserve(16);
    int successes = 0;
    for (; successes < 10; ++successes) {
        const auto generation = static_cast<std::uint64_t>(successes) + 1;
        REQUIRE(link.submit_connect(generation) == Status::ok);
        // The peer stays silent, so only the setup of the stream runs here.
        for (int turn = 0; turn < 20 && link.connects.count() < generation; ++turn) {
            {
                const FailedAllocation failure(successes);
                link.net.poll();
            }
            link.net.wait(5);
        }
        if (link.connects.count() < generation) {
            break; // Nothing was left to fail.
        }
        CHECK(link.connects.status(generation - 1) == Status::io_error);
    }
    CHECK(successes == 2); // The stream and its state.
    REQUIRE(link.drive([&] { return link.connects.count() == 3; }));
    CHECK(link.connects.status(2) == Status::ok);
}

TEST_CASE("an abort in a newer generation has to cover the live stream") {
    TestPki pki(17);
    Link link(pki);
    const auto abort = [&link](std::uint64_t generation, std::uint64_t sequence,
                               std::uint64_t through) {
        return link.net.abort(request(generation, sequence), {through}, link.aborts.receiver());
    };
    REQUIRE(link.submit_connect(2) == Status::ok);
    CHECK(abort(3, 1, 1) == Status::invalid); // Still connecting.
    REQUIRE(link.drive([&] { return link.connects.count() == 1; }));
    REQUIRE(link.connects.status(0) == Status::ok);
    CHECK(abort(3, 1, 1) == Status::invalid);
    CHECK(abort(1, 1, 1) == Status::invalid); // Not greater than the generation it closes.
    REQUIRE(abort(2, 2, 1) == Status::ok);    // Generation 2 itself stays usable.
    fill(link.pool, link.pool.buffer(0), "live");
    REQUIRE(link.net.send(request(2, 3), slot(link.pool, 0, 4), link.sends.receiver()) ==
            Status::ok);
    REQUIRE(link.drive([&] { return link.peer.received == "live"; }));
    CHECK(link.aborts.count() == 1);
    REQUIRE(abort(3, 1, 2) == Status::ok);
    link.net.poll();
    CHECK(link.aborts.status(1) == Status::ok);
    CHECK(abort(4, 1, 1) == Status::ok); // Nothing is live any more.
    link.net.poll();
    link.open(5);
}
