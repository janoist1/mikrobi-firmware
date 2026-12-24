#include "peer.hpp"

#include <doctest.h>

using namespace fixture;

TEST_CASE("start during a drain reconnects after stop goodbye or corrected denial") {
    SUBCASE("stop and start in one tick") {
        Robot r;
        r.ready();
        r.client.stop();
        r.client.start();
        CHECK(r.client.state() == State::draining);
        r.pump();
        CHECK(r.peer.connects == 2);
        r.ready();
    }
    SUBCASE("start behind a blocked goodbye") {
        for (Time wait : {0U, 100'000U}) {
            Robot r;
            r.ready();
            auto &c = r.client;
            r.peer.blocked = true;
            REQUIRE(c.enqueue(c.generation(), Kind::goodbye, "bye") == Status::ok);
            r.step(wait);
            c.start();
            r.peer.blocked = false;
            r.pump();
            CHECK(r.take(1, "bye"));
            CHECK(r.take(8, "\x03\xe8"));
            CHECK(r.peer.connects == 2);
        }
    }
    SUBCASE("denial still draining") {
        Robot r;
        r.begin();
        r.peer.hold_fence = true;
        r.peer.input = "HTTP/1.1 401 Denied\r\n\r\n";
        r.pump();
        REQUIRE(r.client.state() == State::draining);
        r.client.start(); // Without a stop this is no correction.
        r.client.stop();
        r.client.start();
        r.peer.hold_fence = false;
        r.pump();
        CHECK(r.peer.connects == 2);
    }
    SUBCASE("start alone leaves a draining denial in place") {
        Robot r;
        r.begin();
        r.peer.hold_fence = true;
        r.peer.input = "HTTP/1.1 401 Denied\r\n\r\n";
        r.pump();
        r.client.start();
        r.peer.hold_fence = false;
        r.step(90'000'000);
        CHECK(r.client.state() == State::denied);
        CHECK(r.peer.connects == 1);
    }
}

TEST_CASE("the latest owner intent wins and stop drops a server delay") {
    Robot r;
    r.ready();
    r.client.stop();
    r.client.start();
    r.client.stop();
    r.step(60'000'000);
    CHECK(r.client.state() == State::off);
    CHECK(r.peer.connects == 1);

    // The overload close is still in its flush when the owner bounces the link.
    Robot busy;
    busy.begin();
    busy.peer.input = upgrade;
    busy.pump();
    busy.peer.input =
        packet(129, R"({"v":1,"type":"error","fatal":true,"retry_ms":45000,"code":"overload"})");
    busy.pump(1);
    REQUIRE(busy.client.state() == State::closing);
    busy.client.stop();
    busy.client.start();
    busy.pump();
    CHECK(busy.peer.connects == 2);
}

TEST_CASE("a cancel keeps its own slot behind two queued controls") {
    Robot r;
    r.ready();
    auto &c = r.client;
    const auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::control, "health") == Status::ok);
    REQUIRE(c.enqueue(id, Kind::control, "timing") == Status::ok);
    CHECK(c.enqueue(id, Kind::control, "third") == Status::busy);
    CHECK(c.enqueue(id, Kind::cancel, std::string(urgent_limit + 1, 'x'), 1) == Status::invalid);
    const std::string longest(urgent_limit, 'x');
    CHECK(c.enqueue(id, Kind::cancel, longest, 1) == Status::ok);
    CHECK(c.enqueue(id, Kind::cancelled, "reply", 1) == Status::ok);
    r.pump();
    CHECK(c.state() == State::ready);
    CHECK(r.peer.aborts == 0);
    CHECK(r.take(1, "health"));
    CHECK(r.take(1, "timing"));
    CHECK(r.take(1, longest));
    CHECK(r.take(1, "reply"));
    CHECK(r.peer.output.empty());
}

TEST_CASE("a late fence asks for bounded repolls") {
    Robot r;
    r.ready();
    r.peer.hold_fence = true;
    r.client.abort(r.client.generation(), 0);
    r.pump(1);
    CHECK(r.client.next_due() == 60'000);
    for (int i = 0; i < 20; ++i) {
        const auto due = r.client.next_due();
        const auto now = r.peer.clock.now().us;
        REQUIRE(due > now);
        CHECK(due - now <= 60'000);
        r.peer.clock.advance(due - now);
        CHECK(r.client.next_due() == due); // It stays put until the owner polls.
        r.pump(1);
        CHECK(r.client.next_due() == due + 10'000);
    }
    CHECK(r.client.state() == State::draining);
    // A poll just ahead of the trigger leaves the wakeup in place.
    Robot early;
    early.ready();
    early.peer.hold_fence = true;
    early.client.abort(early.client.generation(), 0);
    for (Time wait : {50'001U, 4'999U, 4'999U}) {
        early.peer.clock.advance(wait);
        early.pump(1);
        CHECK(early.client.next_due() == 60'000);
    }
    // An owner that detects late is asked to poll at once, then paced.
    Robot late;
    late.ready();
    late.peer.hold_fence = true;
    late.peer.clock.advance(90'000);
    late.client.abort(late.client.generation(), 0);
    CHECK(late.client.next_due() == 90'000);
    late.pump(1);
    CHECK(late.client.next_due() == 100'000);
}

TEST_CASE("backoff grows across short sessions and resets after a stable one") {
    Robot r;
    const auto drop = [&r](Time lasted) {
        r.ready();
        r.step(1);
        // Traffic keeps the session clear of the idle ping.
        for (Time left = lasted - 1; left;) {
            const auto part = std::min<Time>(left, 10'000'000);
            r.peer.input = packet(130, "data");
            r.step(part);
            left -= part;
        }
        REQUIRE(r.client.state() == State::ready);
        r.peer.input = packet(136, "\x03\xf4");
        r.pump();
        REQUIRE(r.client.state() == State::waiting);
        return r.client.retry_at() - r.peer.clock.now().us;
    };
    Time window = 1'000'000;
    for (int i = 0; i < 8; ++i) {
        const auto delay = drop(i % 2 ? 1 : 4'999'999);
        CHECK(delay >= window / 2);
        CHECK(delay <= window);
        window = std::min<Time>(30'000'000, window * 2);
        r.peer.clock.advance(delay);
    }
    const auto delay = drop(5'000'000);
    CHECK(delay >= 500'000);
    CHECK(delay <= 1'000'000);
}

namespace {
void grow_backoff(Robot &r) {
    for (int i = 0; i < 6; ++i) {
        r.ready();
        r.peer.input = packet(136, "\x03\xf4");
        r.pump();
        REQUIRE(r.client.state() == State::waiting);
        r.peer.clock.advance(r.client.retry_at() - r.peer.clock.now().us);
    }
}
} // namespace

TEST_CASE("one loss after healthy sessions retries soon") {
    Robot r;
    grow_backoff(r);
    for (int i = 0; i < 10; ++i) {
        r.ready();
        for (int part = 0; part < 5; ++part) {
            r.peer.input = packet(130, "data");
            r.step(10'000'000);
        }
        const bool lost = i == 9;
        if (lost) {
            r.peer.read_status = Status::disconnected;
            r.peer.input = "x";
        } else {
            REQUIRE(r.client.enqueue(r.client.generation(), Kind::goodbye, "bye") == Status::ok);
        }
        r.pump();
        REQUIRE(r.client.state() == (lost ? State::waiting : State::off));
    }
    CHECK(r.client.retry_at() - r.peer.clock.now().us <= 1'000'000);
}

TEST_CASE("a goodbye cut short is a clean end without backoff or entropy") {
    for (int fault = 0; fault < 4; ++fault) {
        Robot r;
        grow_backoff(r);
        r.ready();
        auto &c = r.client;
        REQUIRE(c.enqueue(c.generation(), Kind::goodbye, "bye") == Status::ok);
        r.app.entropy = fault == 3;
        r.peer.blocked = fault == 0;
        if (fault == 1) {
            r.peer.input = packet(136, "\x03\xe8");
        } else if (fault == 2) {
            r.peer.write_status = Status::disconnected;
        } else if (fault == 3) {
            r.peer.read_status = Status::disconnected;
            r.peer.input = "x";
        }
        r.step(250'000);
        CHECK(c.state() == State::off);
        r.app.entropy = true;
        r.peer.blocked = false;
        r.peer.write_status = r.peer.read_status = Status::ok;
        r.peer.input.clear();
        const auto connects = r.peer.connects;
        c.start();
        r.pump();
        CHECK(r.peer.connects == connects + 1);
    }
}

TEST_CASE("a server delay is capped and never outlasts stop and start") {
    for (auto value : {"3601", "86400", "18446744073709", "99999999999999999999999"}) {
        Robot r;
        r.begin();
        r.peer.input = std::string("HTTP/1.1 503 Busy\r\nRetry-After: ") + value + "\r\n\r\n";
        r.pump();
        REQUIRE(r.client.state() == State::waiting);
        CHECK(r.client.retry_at() == 3'600'000'000);
        r.client.stop();
        r.client.start();
        // Only the jittered backoff of this failure is left.
        CHECK(r.client.retry_at() >= 500'000);
        CHECK(r.client.retry_at() <= 1'000'000);
        r.step(1'000'000);
        CHECK(r.peer.connects == 2);
    }
    Robot r;
    r.begin();
    r.peer.input = upgrade;
    r.pump();
    r.peer.input =
        packet(129, R"({"v":1,"type":"error","fatal":true,"retry_ms":86400000,"code":"overload"})");
    r.pump();
    CHECK(r.client.retry_at() == 3'600'000'000);
    r.step(3'600'000'000);
    CHECK(r.peer.connects == 2);
}

TEST_CASE("an overlong or old style transient response still retries") {
    const std::string wide(9'000, 'x');
    std::string cookies;
    for (int i = 0; i < 8; ++i) {
        cookies += "Set-Cookie: " + std::string(1'100, 'c') + "\r\n";
    }
    const auto answer = [](const std::string &response) {
        Robot r;
        r.begin();
        r.peer.input = response;
        r.pump();
        r.peer.input.clear();
        return std::make_pair(r.client.state(), r.client.retry_at());
    };
    for (const auto &response :
         {"HTTP/1.1 503 Busy\r\nX: " + wide, "HTTP/1.1 503 " + wide,
          "HTTP/1.1 503 Busy\r\n" + cookies + "\r\n", std::string("HTTP/1.0 503 Busy\r\n\r\n"),
          std::string("HTTP/1.1 503\r\n\r\n"), std::string("HTTP/1.1 503 \xc3\xa9\r\n\r\n")}) {
        CHECK(answer(response).first == State::waiting);
    }
    CHECK(answer("HTTP/1.1 429 Busy\r\nRetry-After: 9\r\n" + cookies).second == 9'000'000);
    // A size or version fault never turns a refusal or an upgrade into a retry.
    const std::string fields(upgrade.substr(upgrade.find("\r\n") + 2));
    for (const auto &response :
         {"HTTP/1.1 401 Denied\r\n" + cookies, "HTTP/1.0 101 Switching Protocols\r\n" + fields,
          "HTTP/1.1 101 Switching Protocols\r\n" + cookies + fields, wide}) {
        CHECK(answer(response).first == State::denied);
    }
}

TEST_CASE("transient HTTP failures survive unusual headers") {
    for (auto status : {"408", "429", "503"}) {
        for (auto header : {"Upgrade: TLS/1.0, HTTP/1.1", "Connection: keep-alive,,",
                            "Connection:", "Retry-After: 5\r\nRetry-After: 20",
                            "Sec-WebSocket-Extensions: x", "no colon"}) {
            Robot r;
            r.begin();
            r.peer.input = std::string("HTTP/1.1 ") + status + " Busy\r\n" + header +
                           "\r\nRetry-After: 9\r\n\r\n";
            r.pump();
            REQUIRE(r.client.state() == State::waiting);
            const bool repeated = Bytes(header).substr(0, 5) == "Retry";
            CHECK(r.client.retry_at() == (repeated ? 20'000'000 : 9'000'000));
        }
    }
}

TEST_CASE("a fenced opener is reported withdrawn and frees the next turn") {
    Robot r;
    r.ready();
    auto &c = r.client;
    const auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::turn_open, "open", 1, 0, 1) == Status::ok);
    REQUIRE(c.enqueue(id, Kind::cancelled, "reply", 1) == Status::ok);
    CHECK(r.app.withdrawn == 1);
    CHECK(r.app.streams_withdrawn == 1);
    CHECK(c.enqueue(id, Kind::turn_open, "again", 1) == Status::stale);
    // Only the writer is under test. IDS-1 makes the gap fatal to a server.
    CHECK(c.enqueue(id, Kind::turn_open, "next", 2) == Status::ok);
    r.pump();
    CHECK(r.take(1, "reply"));
    CHECK(r.take(1, "next"));
    CHECK(r.peer.output.empty());
}

TEST_CASE("a repeated cancel keeps the first answer window") {
    Robot r;
    r.ready();
    auto &c = r.client;
    REQUIRE(c.enqueue(c.generation(), Kind::cancel, "cancel", 1) == Status::ok);
    r.pump();
    REQUIRE(c.next_due() == 1'000'000);
    r.step(500'000);
    REQUIRE(c.enqueue(c.generation(), Kind::cancel, "cancel", 1, 500'000) == Status::ok);
    r.pump();
    CHECK(c.next_due() == 1'000'000);
    r.step(500'000);
    CHECK(c.state() == State::waiting);
}

TEST_CASE("a fault after ready retries with growing backoff") {
    std::vector<std::string> faults{packet(131, ""), packet(129, "\xc1\x80"),
                                    packet(1, std::string(8192, 't')) + packet(128, "a"),
                                    std::string("\x81\x80", 2), packet(136, "a")};
    for (auto code : {"\x03\xea", "\x03\xef", "\x03\xf1", "\x03\xf3"}) {
        faults.push_back(packet(136, code));
    }
    Robot r;
    Time window = 1'000'000;
    for (const auto &fault : faults) {
        r.ready();
        r.peer.input = fault;
        r.pump();
        REQUIRE(r.client.state() == State::waiting);
        const auto delay = r.client.retry_at() - r.peer.clock.now().us;
        CHECK(delay >= window / 2);
        CHECK(delay <= window);
        window = std::min<Time>(30'000'000, window * 2);
        r.peer.clock.advance(delay);
    }
    r.ready();
    CHECK(r.peer.connects == faults.size() + 1);
    // Every port status is a transport loss once the peer has proven itself.
    for (auto status : {Status::verification_failed, Status::unsupported, Status::invalid}) {
        Robot lost;
        lost.ready();
        lost.peer.read_status = status;
        lost.peer.input = "x";
        lost.pump();
        CHECK(lost.client.state() == State::waiting);
    }
}

TEST_CASE("a fault in hello retries unless it answers the offer") {
    const std::string control = R"({"v":1,"type":"error","fatal":true,"code":"invalid_control"})";
    for (const auto &fault :
         {packet(131, ""), packet(130, "media"), packet(129, "{"), packet(129, "\xc1\x80"),
          packet(129, control), packet(136, "\x03\xef"), packet(136, "\x03\xf1"),
          packet(136, "\x03\xf3"), packet(136, "a")}) {
        Robot r;
        r.begin();
        r.peer.input = upgrade;
        r.pump();
        REQUIRE(r.client.state() == State::hello);
        r.peer.input = fault;
        r.pump();
        CHECK(r.client.state() == State::waiting);
    }
    // A session that neither confirms nor refuses proves nothing. A cap outside
    // the negotiable range is a profile fault.
    const auto cap = [](std::uint16_t bytes) { return Decision{Action::confirmed, 0, 0, bytes}; };
    for (const auto &decision : {Decision{}, cap(511), cap(1276)}) {
        Robot r;
        r.begin();
        r.peer.input = upgrade;
        r.pump();
        r.app.forced = decision;
        r.peer.input = packet(129, ack);
        r.pump();
        CHECK(r.client.state() ==
              (decision.action == Action::confirmed ? State::denied : State::waiting));
    }
    // A 1002 ahead of our offer cannot judge it.
    Robot r;
    r.begin();
    r.peer.blocked = true;
    r.peer.input = std::string(upgrade) + packet(136, "\x03\xea");
    r.pump();
    r.peer.blocked = false;
    r.pump();
    CHECK(r.client.state() == State::waiting);
}

TEST_CASE("a denial holds until stop and start") {
    const auto holds = [](Robot &r, const std::string &input) {
        r.peer.input = input;
        r.pump();
        CHECK(r.client.state() == State::denied);
        r.client.start();
        r.step(120'000'000);
        CHECK(r.client.state() == State::denied);
        CHECK(r.peer.connects == 1);
        r.client.stop();
        r.client.start();
        r.pump();
        CHECK(r.peer.connects == 2);
    };
    SUBCASE("1008 after ready") {
        Robot r;
        r.ready();
        holds(r, packet(136, "\x03\xf0"));
    }
    SUBCASE("refused credential") {
        Robot r;
        r.begin();
        holds(r, "HTTP/1.1 401 Denied\r\n\r\n");
    }
    SUBCASE("answers to the offer") {
        const std::string profile =
            R"({"v":1,"type":"error","fatal":true,"code":"unsupported_profile"})";
        std::string unoffered(ack);
        unoffered.replace(unoffered.find("20"), 2, "40");
        for (const auto &answer : {packet(136, "\x03\xf0"), packet(136, "\x03\xea"),
                                   packet(129, profile), packet(129, unoffered)}) {
            Robot r;
            r.begin();
            r.peer.input = upgrade;
            r.pump();
            REQUIRE(r.client.state() == State::hello);
            holds(r, answer);
        }
    }
}

TEST_CASE("a refusal is what the server or its certificate says before the session") {
    const auto refuses = [](const std::string &response) {
        Robot r;
        r.begin();
        r.peer.input = response;
        r.pump();
        return r.client.server_refused();
    };
    for (const auto *status : {"200 OK", "302 Found", "400 Bad", "401 Denied", "403", "404 Gone",
                               "409 Conflict", "426 Upgrade"}) {
        CAPTURE(status);
        CHECK(refuses("HTTP/1.1 " + std::string(status) + "\r\n\r\n"));
    }
    // The client has its own pace for these three. The others are no HTTP or a wrong upgrade.
    for (const auto *response :
         {"HTTP/1.1 408 Late\r\n\r\n", "HTTP/1.1 429 Slow\r\n\r\n", "HTTP/1.1 503 Busy\r\n\r\n",
          "SSH-2.0-x\r\n\r\n", "HTTP/1.1 101 Upgrade\r\n\r\n"}) {
        CAPTURE(response);
        CHECK_FALSE(refuses(response));
    }
    Robot policy;
    policy.begin();
    policy.peer.input = upgrade;
    policy.pump();
    policy.peer.input = packet(136, "\x03\xf0"); // Close 1008.
    policy.pump();
    CHECK(policy.client.state() == State::denied);
    CHECK_FALSE(policy.client.server_refused());

    Robot r;
    r.peer.validation = Status::verification_failed;
    r.begin();
    r.pump();
    REQUIRE(r.client.state() == State::denied);
    CHECK(r.client.server_refused());
    r.peer.validation = Status::ok;
    r.client.stop();
    r.client.start();
    r.pump();
    CHECK(r.peer.connects == 2);
    CHECK_FALSE(r.client.server_refused()); // Nothing is known about this attempt yet.
}
