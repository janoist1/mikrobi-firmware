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
    CHECK(r.client.next_due() == 7'000'000);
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
    r.peer.blocked = true;
    r.pump(2);
    r.peer.blocked = false;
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

namespace {
// A window grants the peer its last microsecond. A late timeout wake starts
// a new local abort budget, even if the original deadline is already past.
void expire_window(Robot &r, Time end) {
    const auto &c = r.client;
    CHECK(c.next_due() == end);
    r.step(end - r.peer.clock.now().us - 1);
    CHECK(r.peer.aborts == 0);
    r.peer.hold_fence = true;
    r.step(5'001);
    CHECK(c.state() == State::draining);
    CHECK(r.peer.aborts == 1);
    CHECK(r.peer.closing.deadline.at.us == end + 105'000);
    CHECK(c.next_due() == end + 65'000);
    r.peer.hold_fence = false;
    r.step(94'000);
    CHECK(c.counts().abort_failures == 0);
    CHECK(c.state() == State::waiting);
    CHECK(c.next_due() == c.retry_at());
}

// Spend every supported delay at once. The timer wakes 20 ms late, the task
// waits 10 ms in the ready queue, then dispatch and one HAL pass take the rest.
void late_wake(Robot &r, Time hard_limit) {
    const auto &c = r.client;
    const auto due = c.next_due();
    CHECK(due == hard_limit - 40'000);
    r.peer.cancel_cost = 1'000;
    r.peer.before_delivery = 8'999;
    const auto loan = r.peer.rx.buffer.handle;
    REQUIRE(r.peer.pool.loaned(loan));
    r.peer.clock.advance(due - r.peer.clock.now().us + 20'000 + 10'000);
    r.pump(1);
    CHECK_FALSE(r.peer.pool.loaned(loan));
    CHECK(r.peer.aborts == 1);
    CHECK(r.peer.retired == c.generation());
    CHECK(r.peer.closing.deadline.at.us == hard_limit);
    CHECK(c.state() == State::waiting);
    CHECK(c.counts().abort_failures == 0);
    CHECK(r.peer.clock.now().us == hard_limit - 1);
}
} // namespace

TEST_CASE("full TLS upgrade hello media and pong windows precede fresh retirement") {
    Robot tls;
    CHECK(tls.client.next_due() == UINT64_MAX);
    tls.peer.stalled_connect = true;
    tls.begin();
    CHECK(tls.peer.opening.deadline.at.us == 10'000'000);
    expire_window(tls, 10'000'000);

    Robot http;
    http.begin();
    CHECK(http.peer.rx.request.deadline.at.us == 10'000'000);
    expire_window(http, 10'000'000);

    Robot hello;
    hello.begin();
    hello.step(800'000);
    hello.peer.input = upgrade;
    hello.pump();
    CHECK(hello.peer.rx.request.deadline.at.us == 5'800'000);
    expire_window(hello, 5'800'000);

    Robot media;
    media.ready();
    media.peer.blocked = true;
    REQUIRE(media.client.enqueue(media.client.generation(), Kind::media, "audio", 1) == Status::ok);
    media.pump();
    CHECK(media.peer.tx.request.deadline.at.us == 250'000);
    expire_window(media, 250'000);

    Robot pong;
    pong.ready();
    CHECK(pong.client.next_due() == 20'000'000);
    pong.step(20'000'000);
    REQUIRE(pong.peer.output.size() == 10);
    expire_window(pong, 30'000'000);
}

TEST_CASE("urgent triggers preserve the asynchronous abort fence") {
    Robot pending;
    pending.ready();
    pending.peer.input = packet(129, "cancel");
    pending.pump();
    late_wake(pending, 100'000);

    Robot sending;
    sending.ready();
    sending.peer.blocked = true;
    REQUIRE(sending.client.enqueue(sending.client.generation(), Kind::cancelled, "reply", 1, 0) ==
            Status::ok);
    sending.pump();
    CHECK(sending.client.next_due() == sending.peer.tx.request.deadline.at.us);
    late_wake(sending, 100'000);

    Robot queued;
    queued.ready();
    auto id = queued.client.generation();
    queued.peer.blocked = true;
    REQUIRE(queued.client.enqueue(id, Kind::control, "session") == Status::ok);
    REQUIRE(queued.client.enqueue(id, Kind::cancel, "cancel", 1, 0) == Status::ok);
    queued.pump();
    CHECK(queued.client.next_due() == queued.peer.tx.request.deadline.at.us);
    late_wake(queued, 100'000);
}

TEST_CASE("delivery before a trigger wins when HAL poll returns late") {
    Robot write;
    write.ready();
    auto id = write.client.generation();
    REQUIRE(write.client.enqueue(id, Kind::media, "audio", 1) == Status::ok);
    write.peer.blocked = true;
    write.pump(2);
    write.peer.blocked = false;
    write.peer.after_delivery = 2'000;
    write.step(249'999);
    CHECK(write.client.state() == State::ready);
    CHECK(write.take(2, "audio"));

    Robot policy;
    policy.ready();
    REQUIRE(policy.client.enqueue(policy.client.generation(), Kind::media, "audio", 1) ==
            Status::ok);
    policy.peer.blocked = true;
    policy.pump(2);
    policy.peer.input = packet(136, "\x03\xf0");
    policy.peer.after_delivery = 2'000;
    policy.step(policy.client.next_due() - 1);
    CHECK(policy.client.state() == State::denied);
    CHECK(policy.client.next_due() == UINT64_MAX);

    Robot hello;
    hello.begin();
    hello.peer.input = upgrade;
    hello.pump();
    hello.peer.input = packet(129, ack);
    hello.peer.after_delivery = 2'000;
    hello.step(4'999'999);
    CHECK(hello.client.state() == State::ready);

    Robot pong;
    pong.ready();
    pong.step(20'000'000);
    REQUIRE(pong.peer.output.size() == 10);
    std::string challenge;
    for (std::size_t i = 2; i < 6; ++i) {
        challenge += static_cast<char>(pong.peer.output[i] ^ pong.peer.output[i + 4]);
    }
    pong.peer.input = packet(138, challenge);
    pong.peer.after_delivery = 2'000;
    pong.step(9'999'999);
    CHECK(pong.client.state() == State::ready);
}

TEST_CASE("a timely abort completion survives late drain processing") {
    Robot r;
    r.ready();
    r.client.abort(r.client.generation(), 0);
    r.peer.after_fence = 10'000;
    r.step(94'000);
    CHECK(r.peer.clock.now().us == 104'000);
    CHECK(r.client.state() == State::waiting);
    CHECK(r.client.counts().abort_failures == 0);
}

TEST_CASE("unparseable retry delays recover on normal jitter") {
    for (auto value :
         {"Fri, 01 Jan 2027 00:00:00 GMT", "12oops", "", "999999999999999999999999999"}) {
        Robot r;
        r.begin();
        r.peer.input = std::string("HTTP/1.1 503 Busy\r\nRetry-After: ") + value + "\r\n\r\n";
        r.pump();
        REQUIRE(r.client.state() == State::waiting);
        const auto due = r.client.next_due();
        CHECK(due >= 500'000);
        CHECK(due <= 1'000'000);
        r.step(due - 1);
        CHECK(r.peer.connects == 1);
        r.step(1);
        CHECK(r.peer.connects == 2);
        r.ready();
    }
}

TEST_CASE("cancelled has one second from the completed cancel write") {
    for (bool answer : {false, true}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        r.peer.chunk = 1;
        REQUIRE(c.enqueue(c.generation(), Kind::cancel, "cancel", 1, 0) == Status::ok);
        r.pump(2);
        r.peer.chunk = send_capacity;
        r.peer.after_delivery = 5'000;
        r.step(55'000);
        CHECK(r.take(1, "cancel"));
        CHECK(c.next_due() == 1'055'000);
        r.peer.input = packet(129, "other");
        r.step(994'999);
        CHECK(c.state() == State::ready);
        CHECK(c.next_due() == 1'055'000);
        if (answer) {
            r.peer.input = packet(129, "cancelled");
            r.peer.after_delivery = 5'001;
            r.pump();
            CHECK(c.state() == State::ready);
            CHECK(r.peer.aborts == 0);
        } else {
            r.step(5'001);
            CHECK(c.state() == State::waiting);
            CHECK(r.peer.closing.deadline.at.us == 1'160'000);
        }
    }
}

TEST_CASE("TLS and upgrade each grant the last microsecond") {
    Robot r;
    r.peer.stalled_connect = true;
    r.begin();
    r.peer.stalled_connect = false;
    r.peer.after_delivery = 5'001;
    r.step(9'999'999);
    REQUIRE(r.client.state() == State::upgrading);
    CHECK(r.client.next_due() == 19'999'999);
    r.peer.input = upgrade;
    r.peer.after_delivery = 5'001;
    r.step(9'994'998);
    CHECK(r.client.state() == State::hello);
    CHECK(r.client.next_due() == 24'999'998);
}

TEST_CASE("pong window starts when the complete ping is written") {
    Robot r;
    r.ready();
    r.peer.blocked = true;
    r.step(20'000'000);
    r.peer.blocked = false;
    r.step(200'000);
    CHECK(r.client.next_due() == 30'200'000);
    r.step(9'999'999);
    CHECK(r.client.state() == State::ready);
    r.step(1);
    CHECK(r.client.state() == State::waiting);
}

TEST_CASE("same poll hello acknowledgement follows callback order") {
    for (bool write_first : {false, true}) {
        Robot r;
        r.begin();
        r.peer.blocked = true;
        r.peer.output.clear();
        r.peer.input = upgrade;
        r.pump();
        REQUIRE(r.client.state() == State::hello);
        REQUIRE(r.peer.output.empty());
        r.peer.input = packet(129, ack);
        r.peer.write_first = write_first;
        r.peer.blocked = false;
        r.pump();
        CHECK(r.app.negotiated == write_first);
        CHECK(r.client.state() == (write_first ? State::ready : State::waiting));
        CHECK(r.take(1, Bytes(r.app.offer_text.data(), r.app.offer_size)));
        if (!write_first) {
            CHECK(r.take(8, "\x03\xea"));
        }
    }
    // Completing a later pong must not move the hello boundary.
    Robot ping;
    ping.begin();
    ping.peer.input = upgrade;
    ping.pump();
    ping.peer.input = packet(137, "probe");
    ping.pump(1);
    ping.peer.input = packet(129, ack);
    ping.pump();
    CHECK(ping.client.state() == State::ready);
}

TEST_CASE("session timers cannot preempt a bounded protocol close") {
    for (bool ping : {false, true}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        if (ping) {
            r.step(20'000'000);
        } else {
            REQUIRE(c.enqueue(c.generation(), Kind::cancel, "cancel", 1) == Status::ok);
            r.pump();
        }
        r.peer.output.clear();
        const auto due = c.next_due();
        r.peer.clock.advance(due - r.peer.clock.now().us - 1);
        r.peer.input = packet(131, "");
        r.pump(1);
        REQUIRE(c.state() == State::closing);
        CHECK(c.next_due() == due - 1 + 250'000);
        r.step(1);
        CHECK(r.take(8, "\x03\xea"));
        CHECK(c.state() == State::waiting);
    }
}
