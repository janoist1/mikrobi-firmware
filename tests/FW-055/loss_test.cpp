#include <doctest.h>

#include "network_fixture.hpp"
#include "peer.hpp"
#include "radio.hpp"
#include "source.hpp"

using namespace mikrobi;

namespace {

// The real socket client and TLS port on a scripted radio, with the rule for the composition:
// stop when the number changes, start with the new one. No product code does this yet, see FW-067.
struct Robot {
    explicit Robot(test::TestPki &pki)
        : peer(pki), net(host::TlsTrust::create({pki.authority_der()}),
                         {{"robot.test", "127.0.0.1"}}, pool, station.clock, utc),
          client(net, station.clock, app, test::endpoint("robot.test", peer.port()), slot(0),
                 slot(1)) {
        source.answers.push_back(test::kJuly2026);
    }
    wss::Slot slot(std::uint16_t index) {
        const auto buffer = pool.buffer(index);
        return {buffer, pool.core_data(buffer.handle)};
    }
    void poll() {
        station.link.poll();
        time.poll(station.link.online());
        if (const auto ready = time.ready(); ready != seen) {
            seen = ready;
            client.stop();
            if (ready != 0) {
                client.start();
            }
        }
        client.poll();
    }
    template <typename Done> bool drive(Done done) {
        for (int turn = 0; turn < 2'000 && !done(); ++turn) {
            poll();
            peer.step();
            net.wait(2);
        }
        return done();
    }

    test::Station station;
    tls::TrustedClock utc{station.clock, {test::kJuly2026}, {test::kJuly2026 + 2 * test::kYearUs}};
    test::Source source;
    tls::TimeKeeper time{source, station.clock, utc};
    host::BufferPool pool{1, 2, wss::send_capacity};
    test::TlsPeer peer;
    host::TlsNetwork net;
    fixture::App app;
    wss::Client client;
    std::uint32_t seen = 0;
};

} // namespace

TEST_CASE("a radio lost during the TLS handshake ends it and the next connection starts over") {
    test::TestPki pki(56);
    Robot r(pki);
    r.peer.silent = true;
    r.poll();
    CHECK(r.client.state() == wss::State::off); // Nothing before the radio is up.
    r.station.go_online();
    REQUIRE(r.drive([&] { return r.peer.accepted() == 1; }));
    REQUIRE(r.client.state() == wss::State::connecting);

    r.station.say(test::Kind::down, test::Loss::lost);
    // No answer of the peer and no deadline is needed for this.
    for (int turn = 0; turn < 3; ++turn) {
        r.poll();
    }
    CHECK(r.client.state() == wss::State::off);
    CHECK(r.app.tokens == 0);
    CHECK(r.client.counts().abort_failures == 0);
    r.station.clock.advance(400'000); // The link still waits, and so does the client.
    r.poll();
    CHECK(r.client.state() == wss::State::off);

    r.peer.silent = false;
    r.station.sleep();
    r.station.connect();
    r.poll();
    // The client also keeps its own backoff.
    r.station.clock.advance(1'000'000);
    REQUIRE(r.drive([&] { return r.client.state() == wss::State::upgrading; }));
    CHECK(r.peer.accepted() == 2);
    CHECK(r.client.counts().full == 1);
    r.client.stop();
    r.poll();
    CHECK(r.drive([&] { return r.client.state() == wss::State::off; }));
}

TEST_CASE("a client that was denied under a wrong time connects after the correction") {
    test::TestPki pki(57);
    Robot r(pki);
    r.source.answers = {test::kJuly2026 + test::kYearUs}; // Believable, but the server has expired.
    r.station.go_online();
    REQUIRE(r.drive([&] { return r.client.state() == wss::State::denied; }));
    r.station.clock.advance(100'000'000);
    for (int turn = 0; turn < 3; ++turn) {
        r.poll();
    }
    CHECK(r.client.state() == wss::State::denied);
    r.source.answers = {test::kJuly2026};
    r.poll();
    REQUIRE(r.drive([&] {
        r.station.clock.advance(1'000);
        return r.client.state() == wss::State::upgrading;
    }));
    r.client.stop();
    r.poll();
    CHECK(r.drive([&] { return r.client.state() == wss::State::off; }));
}
