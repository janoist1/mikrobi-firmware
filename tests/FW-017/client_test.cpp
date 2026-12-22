#include "peer.hpp"
#include "tls_network.hpp"
#include "tls_stream.hpp"

#include <doctest.h>

using namespace fixture;
TEST_CASE("upgrade follows validated TLS and confirms hello before media") {
    Robot r;
    auto &c = r.client;
    c.start();
    CHECK(r.peer.connects == 0);
    r.peer.chunk = 1;
    r.pump(500);
    CHECK(r.app.power);
    const auto &s = r.peer.output;
    CHECK(s.find("GET /mikrobi/v1/ HTTP/1.1\r\nHost: fixture.invalid:8443\r\n") == 0);
    for (auto line :
         {"Upgrade: websocket", "Connection: Upgrade", "Sec-WebSocket-Version: 13",
          "Sec-WebSocket-Protocol: mikrobi.v1", "Sec-WebSocket-Key: AAECAwQFBgcICQoLDA0ODw=="}) {
        CHECK(s.find(std::string("\r\n") + line + "\r\n") != Bytes::npos);
    }
    CHECK(s.find("\r\nAuthorization: Bearer " + r.app.token + "\r\n") != Bytes::npos);
    CHECK(s.find(r.app.token) == s.rfind(r.app.token));
    r.peer.output.clear();
    r.peer.input = upgrade;
    r.pump(600);
    CHECK(c.state() == State::hello);
    CHECK(c.enqueue(c.generation(), Kind::media, "a", 1) != Status::ok);
    CHECK(r.take(1, r.app.hello()));
    r.peer.input = packet(129, ack);
    r.pump(200);
    CHECK(c.state() == State::ready);
    CHECK_FALSE(r.app.power);
}

TEST_CASE("missing trust and bad TLS never expose the bearer") {
    Robot r;
    host::InjectedWallClock wall(r.peer.clock);
    host::TlsNetwork network(nullptr, {}, r.peer.pool, r.peer.clock, wall);
    Client denied(network, r.peer.clock, r.app, endpoint(), r.peer.slot(0), r.peer.slot(1));
    denied.start();
    for (int i = 0; i < 5; ++i) {
        denied.poll();
    }
    CHECK(denied.state() == State::denied);
    r.peer.validation = Status::verification_failed;
    r.begin();
    r.step(80'000'000);
    CHECK(r.client.state() == State::denied);
    CHECK(r.peer.connects == 1);
    CHECK(r.app.tokens == 0);
    CHECK(r.client.counts().unknown == 0);
    CHECK(r.app.holds == r.app.releases);
}

TEST_CASE("malformed upgrade or injected header fails closed") {
    for (auto replacement :
         {"Sec-WebSocket-Protocol: other",
          "Sec-WebSocket-Protocol: mikrobi.v1\r\nSec-WebSocket-Extensions: deflate",
          "Sec-WebSocket-Protocol: mikrobi.v1\r\nSec-WebSocket-Protocol: mikrobi.v1",
          "Sec-WebSocket-Protocol: mikrobi.v1\r\n bad", "Other: value"}) {
        Robot r;
        r.begin();
        r.peer.input = upgrade;
        constexpr Bytes protocol = "Sec-WebSocket-Protocol: mikrobi.v1";
        r.peer.input.replace(upgrade.find(protocol), protocol.size(), replacement);
        r.pump();
        CHECK(r.client.state() == State::denied);
    }
    for (auto field : {"Bz3q", "WebSocket\r\n", "UpGrAdE", "HTTP/1.1"}) {
        Robot r;
        r.begin();
        r.peer.input = upgrade;
        r.peer.input.at(upgrade.find(field)) = '!';
        r.pump();
        CHECK(r.client.state() == State::denied);
    }
    Robot r;
    r.app.bad_token = true;
    r.begin();
    CHECK(r.peer.output.empty());
    CHECK(r.client.state() == State::denied);
}

TEST_CASE("hello and TLS deadlines restore handshake power at equality") {
    Robot r;
    r.begin();
    r.step(2'000'000);
    r.peer.input = upgrade;
    r.pump();
    r.step(4'999'999);
    CHECK(r.app.power);
    r.peer.input = packet(129, ack);
    r.step(1);
    CHECK(r.client.state() == State::waiting);
    CHECK_FALSE(r.app.negotiated);
    CHECK_FALSE(r.app.power);
    Robot stalled;
    stalled.peer.stalled_connect = true;
    stalled.begin();
    stalled.step(stalled.peer.opening.deadline.at.us);
    CHECK_FALSE(stalled.app.power);
    CHECK(stalled.app.tokens == 0);
}

TEST_CASE("only successful TLS classifications count across retries") {
    Robot r;
    for (auto kind :
         {hal::TlsResumption::unknown, hal::TlsResumption::full, hal::TlsResumption::resumed}) {
        r.peer.type = kind;
        r.ready();
        auto id = r.client.generation();
        r.client.abort(id, r.peer.clock.now().us);
        r.pump();
        r.client.stop();
        r.peer.clock.advance(r.client.retry_at() - r.peer.clock.now().us);
    }
    CHECK(r.client.counts().unknown == 1);
    CHECK(r.client.counts().full == 1);
    CHECK(r.client.counts().resumed == 1);
}

TEST_CASE("media deadline survives prefix writes and expires at 250 ms") {
    Robot r;
    r.ready();
    auto &c = r.client;
    r.peer.chunk = 1;
    REQUIRE(c.enqueue(c.generation(), Kind::media, "audio", 1) == Status::ok);
    r.pump(2);
    r.peer.blocked = true;
    r.step(249'999);
    CHECK(r.peer.tx.request.deadline.at.us == 250'000);
    CHECK(c.state() == State::ready);
    r.step(1);
    CHECK(c.state() == State::waiting);
    CHECK(r.peer.retired >= 1);
}

TEST_CASE("abort fences immediately and drains late loans before reuse") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    r.peer.blocked = true;
    REQUIRE(c.enqueue(id, Kind::media, "audio", 1) == Status::ok);
    r.pump();
    auto old = r.peer.tx;
    r.peer.delay = true;
    r.step(60'000);
    c.abort(id, 0);
    c.abort(id, 50'000);
    CHECK(r.peer.aborts == 1);
    CHECK(r.peer.retired == id);
    CHECK(r.peer.closing.deadline.at.us == 100'000);
    CHECK(r.peer.pool.loaned(old.buffer.handle));
    r.step(2'000'000);
    CHECK(c.state() == State::draining);
    CHECK(r.peer.connects == 1);
    r.peer.blocked = false;
    r.peer.delay = false;
    r.pump();
    CHECK(c.counts().abort_failures == 1);
    r.ready();
    CHECK(c.generation() > id);
    REQUIRE(c.enqueue(c.generation(), Kind::media, "new", 1) == Status::ok);
    r.pump(1);
    old.receiver.notify(old.receiver.context,
                        {{old.request.operation, Status::io_error}, old.buffer.handle, 0});
    c.abort(id, 0);
    CHECK(c.enqueue(id, Kind::media, "old", 1) == Status::stale);
    r.pump();
    CHECK(r.take(2, "new"));
    CHECK(c.state() == State::ready);
}

TEST_CASE("rejected fence and failed send still retire all work") {
    Robot r;
    r.ready();
    auto id = r.client.generation();
    r.peer.abort_result = Status::busy;
    r.peer.admission = Status::disconnected;
    REQUIRE(r.client.enqueue(id, Kind::control, "control") == Status::ok);
    r.pump();
    CHECK(r.peer.retired == id);
    CHECK(r.client.counts().abort_failures == 1);
    CHECK(r.client.state() == State::waiting);
    CHECK_FALSE(r.peer.pool.loaned(r.peer.pool.buffer(1).handle));
}

TEST_CASE("jitter grows within bounds and respects admission delay") {
    Robot r;
    r.begin();
    r.peer.input = "HTTP/1.1 429 Busy\r\nRetry-After: 65\r\n\r\n";
    r.pump();
    CHECK(r.client.retry_at() == 65'000'000);
    r.step(64'999'999);
    CHECK(r.peer.connects == 1);
    r.step(1);
    CHECK(r.peer.connects == 2);
    Time window = 2'000'000;
    for (int i = 0; i < 9; ++i) {
        r.peer.input = "HTTP/1.1 503 Busy\r\n\r\n";
        r.pump();
        REQUIRE(r.client.state() == State::waiting);
        auto delay = r.client.retry_at() - r.peer.clock.now().us;
        CHECK(delay > window / 2);
        CHECK(delay <= window);
        r.step(delay);
        window = std::min<Time>(30'000'000, window * 2);
    }
    Robot a, b;
    b.app.seed = 29;
    for (auto *p : {&a, &b}) {
        p->begin();
        p->peer.input = "HTTP/1.1 503 Busy\r\n\r\n";
        p->pump();
        CHECK(p->client.retry_at() >= 500'000);
        CHECK(p->client.retry_at() <= 1'000'000);
    }
    CHECK(a.client.retry_at() != b.client.retry_at());
}

TEST_CASE("policy and version denial stop retries while overload defers") {
    for (auto status : {301, 400, 401, 403, 404, 409, 426}) {
        Robot r;
        r.begin();
        r.peer.input = "HTTP/1.1 " + std::to_string(status) + " Denied\r\n\r\n";
        r.pump();
        r.client.start();
        r.step(90'000'000);
        CHECK(r.peer.connects == 1);
        CHECK(r.client.state() == State::denied);
    }
    for (auto code : {"policy", "unsupported_profile", "overload"}) {
        Robot r;
        r.begin();
        r.peer.input = upgrade;
        r.pump();
        r.peer.input = packet(
            129, std::string(R"({"v":1,"type":"error","fatal":true,"retry_ms":45000,"code":")") +
                     code + R"("})");
        r.pump();
        if (Bytes(code) == "overload") {
            CHECK(r.client.retry_at() == 45'000'000);
        } else {
            CHECK(r.client.state() == State::denied);
        }
    }
    Robot r;
    r.begin();
    r.peer.input = upgrade;
    r.pump();
    r.peer.output.clear();
    std::string bad(ack);
    bad.replace(bad.find("20"), 2, "40");
    r.peer.input = packet(129, bad);
    r.pump();
    CHECK(r.take(8, "\x03\xea"));
    CHECK(r.client.state() == State::denied);
}

TEST_CASE("reconnect discards partial frames and clears the upgrade slot") {
    Robot r;
    r.ready();
    auto id = r.client.generation();
    r.peer.input = packet(1, "partial");
    r.pump();
    r.client.abort(id, 0);
    r.pump();
    r.step(r.client.retry_at());
    CHECK(r.client.state() == State::upgrading);
    const auto slot = r.peer.slot(0);
    CHECK(std::all_of(slot.data, slot.data + slot.buffer.bytes, [](auto b) { return b == 0; }));
    r.ready();
    r.peer.input = packet(129, "clean");
    r.pump();
    REQUIRE(r.app.messages.size() == 1);
    CHECK((r.app.messages.front() == "clean"));
}

TEST_CASE("a simultaneous failed write cannot hide a peer denial") {
    Robot r;
    r.ready();
    auto &c = r.client;
    REQUIRE(c.enqueue(c.generation(), Kind::media, "audio", 1) == Status::ok);
    r.pump(1);
    r.peer.write_status = Status::disconnected;
    r.peer.input = packet(136, "\x03\xf0");
    r.pump();
    CHECK(c.state() == State::denied);
    CHECK(r.peer.aborts == 1);
}
