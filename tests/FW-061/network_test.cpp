#include <doctest.h>

#include <thread>

#include "network_fixture.hpp"

using mikrobi::hal::BufferCompletion;
using mikrobi::hal::TlsResumption;
using namespace mikrobi::test;

TEST_CASE("a validated stream moves bytes both ways and reports a full handshake") {
    TestPki pki(1);
    Link link(pki);
    link.open(1);
    CHECK(link.connects.all[0].resumption == TlsResumption::full);
    fill(link.pool, link.pool.buffer(0), "ping");
    REQUIRE(link.net.receive(request(1, 2), link.pool.buffer(1), link.receives.receiver()) ==
            Status::ok);
    REQUIRE(link.net.send(request(1, 3), slot(link.pool, 0, 4), link.sends.receiver()) ==
            Status::ok);
    link.peer.outgoing = "pong";
    REQUIRE(link.drive([&] { return link.receives.count() == 1 && link.peer.received == "ping"; }));
    CHECK(link.sends.count() == 1);
    CHECK(link.sends.all[0].bytes == 4);
    CHECK(text(link.pool, link.receives.all[0]) == "pong");
    CHECK_FALSE(link.any_loaned());
}

TEST_CASE("connections without a valid chain, host name or date are refused") {
    TestPki pki(2);
    TestPki other(3);
    TestPki expired_authority(4, "robot.test", {}, {"20250101000000", "20260201000000"});
    const auto refuse = [](Link &link, const std::string &host = "robot.test") {
        CHECK(link.connect(1, host) == Status::verification_failed);
        CHECK(link.connects.all[0].resumption == TlsResumption::unknown);
        CHECK(link.peer.accepted() == 1);
        CHECK(link.net.send(request(1, 2), link.pool.buffer(0), link.sends.receiver()) ==
              Status::disconnected);
        for (int turn = 0; turn < 5; ++turn) {
            link.net.poll();
            link.peer.step();
        }
        CHECK(link.connects.count() == 1);
        CHECK(link.peer.received.empty());
        CHECK_FALSE(link.peer.established());
    };
    SUBCASE("unknown authority") {
        Link link(pki, other);
        refuse(link);
    }
    SUBCASE("wrong host name") {
        Link link(pki);
        refuse(link, "other.test");
    }
    SUBCASE("expired") {
        Link link(pki);
        link.wall.set({kJuly2026 + kYearUs});
        refuse(link);
    }
    SUBCASE("not valid yet") {
        Link link(pki);
        link.wall.set({kJuly2026 - kYearUs});
        refuse(link);
    }
    SUBCASE("expired authority") {
        Link link(expired_authority);
        refuse(link);
    }
}

TEST_CASE("unknown time and missing trust refuse before contacting the peer") {
    TestPki pki(5);
    Link link(pki);
    link.wall.set_unknown();
    CHECK(link.connect(1) == Status::clock_unknown);
    link.wall.set({kJuly2026});
    CHECK(link.submit_connect(1) == Status::invalid); // A failed stream needs a new generation.
    CHECK(link.submit_connect(2, "no_such/host") == Status::invalid);
    CHECK(link.submit_connect(2, "") == Status::invalid);
    CHECK(link.connect(2, "unlisted.test") == Status::io_error);
    link.peer.step();
    CHECK(link.peer.accepted() == 0);

    CHECK(TlsTrust::create({}) == nullptr);
    CHECK(TlsTrust::create({pki.authority_der(), {1, 2, 3}}) == nullptr);
    TlsNetwork untrusting(nullptr, {{"robot.test", "127.0.0.1"}}, link.pool, link.clock, link.wall);
    CHECK(untrusting.connect(request(1, 1), endpoint("robot.test", link.peer.port()),
                             link.connects.receiver()) == Status::unsupported);
}

TEST_CASE("a large send completes with a record sized prefix and continues in order") {
    TestPki pki(6);
    Link link(pki);
    link.open(1);
    std::string payload(10'000, ' ');
    for (std::size_t index = 0; index < payload.size(); ++index) {
        payload[index] = static_cast<char>('a' + index % 23);
    }
    std::size_t sent = 0;
    std::uint64_t sequence = 2;
    std::vector<std::uint32_t> prefixes;
    while (sent < payload.size()) {
        const auto rest = payload.substr(sent);
        fill(link.pool, link.pool.buffer(0), rest);
        REQUIRE(link.net.send(request(1, sequence++), slot(link.pool, 0, rest.size()),
                              link.sends.receiver()) == Status::ok);
        REQUIRE(link.drive([&] { return link.sends.count() == prefixes.size() + 1; }));
        REQUIRE(link.sends.status(prefixes.size()) == Status::ok);
        prefixes.push_back(link.sends.all.back().bytes);
        sent += prefixes.back();
    }
    CHECK(prefixes == std::vector<std::uint32_t>{4'096, 4'096, 1'808});
    REQUIRE(link.drive([&] { return link.peer.received.size() >= payload.size(); }));
    CHECK(link.peer.received == payload);
}

TEST_CASE("a blocked send times out once, breaks the stream and returns queued buffers") {
    TestPki pki(7);
    Link link(pki);
    link.open(1);
    const auto sequence = link.block_sends(1);
    const auto send = [&](std::uint64_t offset, std::uint16_t index, std::uint64_t due_us) {
        return link.net.send(request(1, sequence + offset, due_us), slot(link.pool, index, 9),
                             link.sends.receiver());
    };
    REQUIRE(send(0, 1, 50) == Status::ok);
    REQUIRE(send(1, 2, 500) == Status::ok);
    link.clock.advance(50);
    link.net.poll();
    REQUIRE(link.sends.count() == 1); // Expired in the queue, nothing on the wire yet.
    CHECK(link.sends.status(0) == Status::timed_out);
    CHECK(link.sends.all[0].buffer.slot == 1);
    REQUIRE(link.net.receive(request(1, sequence + 2, 500), link.pool.buffer(3),
                             link.receives.receiver()) == Status::ok); // The stream is still up.

    link.clock.advance(50);
    link.net.poll();
    REQUIRE(link.sends.count() == 3);
    CHECK(link.sends.status(1) == Status::timed_out);
    CHECK(link.sends.all[1].buffer.slot == 0);
    CHECK(link.sends.status(2) == Status::disconnected);
    REQUIRE(link.receives.count() == 1);
    CHECK(link.receives.status(0) == Status::disconnected);
    CHECK_FALSE(link.any_loaned());
    CHECK(send(3, 1, 500) == Status::disconnected);
    link.net.poll();
    CHECK(link.sends.count() == 3);
}

TEST_CASE("abort returns blocked work first, resets the peer and allows a new stream") {
    TestPki pki(8);
    Link link(pki);
    link.open(1);
    const auto sequence = link.block_sends(1);
    REQUIRE(link.net.receive(request(1, sequence), link.pool.buffer(1), link.receives.receiver()) ==
            Status::ok);
    struct Fence {
        Link *link;
        bool drained = false;
    } fence{&link};
    CHECK(link.net.abort(request(1, sequence + 1), {1}, link.aborts.receiver()) == Status::invalid);
    REQUIRE(link.net.abort(request(2, 1), {1},
                           {&fence, [](void *context, const mikrobi::hal::Completion &) noexcept {
                                auto &self = *static_cast<Fence *>(context);
                                self.drained = self.link->sends.count() == 1 &&
                                               self.link->receives.count() == 1 &&
                                               !self.link->any_loaned();
                            }}) == Status::ok);
    link.net.poll();
    CHECK(fence.drained);
    CHECK(link.sends.status(0) == Status::cancelled);
    CHECK(link.receives.status(0) == Status::cancelled);
    CHECK(link.net.send(request(1, sequence + 2), link.pool.buffer(0), link.sends.receiver()) ==
          Status::stale);

    // The returned buffer stays untouched although the old peer keeps talking.
    fill(link.pool, link.pool.buffer(1), "mine");
    link.peer.outgoing = "late";
    link.peer.reading = true;
    REQUIRE(link.drive([&] { return link.peer.lost; }));
    CHECK(link.receives.count() == 1);
    CHECK(text(link.pool, {{}, link.pool.buffer(1).handle, 4}) == "mine");

    link.peer.received.clear();
    link.peer.outgoing.clear();
    link.open(3);
    fill(link.pool, link.pool.buffer(0), "again");
    REQUIRE(link.net.send(request(3, 2), slot(link.pool, 0, 5), link.sends.receiver()) ==
            Status::ok);
    REQUIRE(link.drive([&] { return link.peer.received == "again"; }));
    REQUIRE(link.net.abort(request(4, 1), {3}, link.aborts.receiver()) == Status::ok);
    REQUIRE(link.net.abort(request(4, 2), {3}, link.aborts.receiver()) == Status::busy);
    link.net.poll();
    REQUIRE(link.net.abort(request(4, 2), {3}, link.aborts.receiver()) == Status::ok);
    link.net.poll(); // Aborting a closed stream succeeds.
    REQUIRE(link.aborts.count() == 2);
    CHECK(link.aborts.status(1) == Status::ok);
}

TEST_CASE("abort resets the connection instead of flushing accepted bytes") {
    TestPki pki(13);
    Link link(pki);
    link.open(1);
    const auto sequence = link.block_sends(1);
    REQUIRE(link.net.abort(request(2, sequence), {1}, link.aborts.receiver()) == Status::ok);
    link.net.poll();
    link.peer.reading = true;
    REQUIRE(link.drive([&] { return link.peer.lost; }));
    CHECK(link.peer.received.size() < link.accepted_bytes);
}

TEST_CASE("data that arrived before a disconnect is delivered before the loss") {
    TestPki pki(9);
    Link link(pki);
    link.open(1);
    link.peer.outgoing = "bye";
    link.peer.step();
    link.peer.hang_up();
    const auto receiver = link.receives.receiver();
    REQUIRE(link.net.receive(request(1, 2), link.pool.buffer(0), receiver) == Status::ok);
    REQUIRE(link.net.receive(request(1, 3), link.pool.buffer(1), receiver) == Status::ok);
    CHECK(link.net.receive(request(1, 4), link.pool.buffer(2), receiver) == Status::busy);
    CHECK_FALSE(link.pool.loaned(link.pool.buffer(2).handle));
    REQUIRE(link.drive([&] { return link.receives.count() == 2; }));
    CHECK(text(link.pool, link.receives.all[0]) == "bye");
    CHECK(link.receives.status(1) == Status::disconnected);
    CHECK(link.receives.all[1].bytes == 0);
    CHECK(link.net.receive(request(1, 5), link.pool.buffer(0), receiver) == Status::disconnected);
    link.open(2);
}

TEST_CASE("unanswered, refused and cancelled connects each complete once") {
    TestPki pki(10);
    Link link(pki);
    link.peer.silent = true;
    REQUIRE(link.submit_connect(1, "robot.test", 100) == Status::ok);
    CHECK(link.submit_connect(2) == Status::busy);
    REQUIRE(link.drive([&] { return link.peer.accepted() == 1; }));
    link.clock.advance(99);
    link.net.poll();
    CHECK(link.connects.count() == 0);
    link.clock.advance(1);
    link.net.poll();
    REQUIRE(link.connects.count() == 1);
    CHECK(link.connects.status(0) == Status::timed_out);

    REQUIRE(link.submit_connect(2) == Status::ok);
    REQUIRE(link.drive([&] { return link.peer.accepted() == 2; }));
    link.net.cancel({2});
    link.net.cancel({2});
    link.net.poll();
    link.net.poll();
    REQUIRE(link.connects.count() == 2);
    CHECK(link.connects.status(1) == Status::cancelled);

    std::uint16_t closed_port = 0;
    {
        const TlsPeer gone(pki);
        closed_port = gone.port();
    }
    REQUIRE(link.net.connect(request(3, 1), endpoint("robot.test", closed_port),
                             link.connects.receiver()) == Status::ok);
    REQUIRE(link.drive([&] { return link.connects.count() == 3; }));
    CHECK(link.connects.status(2) == Status::io_error);
}

TEST_CASE("robots on separate threads keep their streams apart") {
    const auto robot = [](std::uint32_t seed, std::string &received) {
        TestPki pki(seed);
        Link link(pki);
        const auto message = "robot " + std::to_string(seed);
        if (link.submit_connect(1) != Status::ok ||
            !link.drive([&] { return link.connects.count() == 1 && link.peer.established(); })) {
            return;
        }
        fill(link.pool, link.pool.buffer(0), message);
        if (link.net.send(request(1, 2), slot(link.pool, 0, message.size()),
                          link.sends.receiver()) == Status::ok) {
            link.drive([&] { return link.peer.received.size() >= message.size(); });
        }
        received = link.peer.received;
    };
    std::string first;
    std::string second;
    std::thread other(robot, 11, std::ref(first));
    robot(12, second);
    other.join();
    CHECK(first == "robot 11");
    CHECK(second == "robot 12");
}
