#include "peer.hpp"

#include <doctest.h>

using namespace fixture;
TEST_CASE("bounded fragments preserve ping and adjacent messages") {
    Robot r;
    r.ready();
    r.peer.chunk = 1;
    r.peer.input =
        packet(1, "a\xc2") + packet(137, "probe") + packet(128, "\xa2") + packet(130, "data");
    r.pump(60);
    REQUIRE(r.app.messages.size() == 2);
    CHECK((r.app.messages[0] == "a\xc2\xa2"));
    CHECK((r.app.messages[1] == "data"));
    CHECK(r.take(10, "probe"));
    r.peer.chunk = send_capacity;
    r.peer.input =
        packet(1, std::string(8192, 'a')) + packet(128, "") + packet(130, std::string(528, 'b'));
    r.pump();
    REQUIRE(r.app.messages.size() == 4);
    CHECK(r.app.messages[2].size() == 8192);
    CHECK(r.app.messages[3].size() == 528);
}

TEST_CASE("malformed framing UTF8 and aggregate overflow close with exact codes") {
    auto reject = [](const std::string &bytes, Bytes code) {
        Robot r;
        r.ready();
        r.peer.input = bytes;
        r.pump();
        CHECK(r.app.messages.empty());
        CHECK(r.take(8, code));
    };
    for (const auto &invalid :
         {packet(128, ""), packet(1, "a") + packet(2, ""), packet(193, ""), packet(9, "a"),
          packet(131, ""), packet(137, std::string(126, 'x')), packet(136, "a"),
          packet(136, "\x03\xed"), std::string("\x81\x80"), std::string("\x81\x7e\0\x01", 4)}) {
        reject(invalid, "\x03\xea");
    }
    for (auto invalid : {"\xc1\x80", "\xf4\x90\x80\x80", "\xed\xa0\x80", "\xe2\x80"}) {
        reject(packet(129, invalid), "\x03\xef");
    }
    reject(packet(136, "\x03\xe8\xff"), "\x03\xef");
    reject(packet(1, std::string(8192, 't')) + packet(128, "a"), "\x03\xf1");
    reject(packet(2, std::string(528, 'b')) + packet(128, "b"), "\x03\xf1");
    reject(std::string("\x82\x7f\0\0\0\0\0\x01\0\0", 10), "\x03\xf1");
}

TEST_CASE("one ordered writer reserves controls and rotates masks") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    const std::string long_frame(528, 'a');
    for (auto s : {"a", "b", "c"}) {
        CHECK(c.enqueue(id, Kind::media, s, 1) == Status::ok);
    }
    CHECK(c.enqueue(id, Kind::media, "d", 1) == Status::busy);
    CHECK(c.enqueue(id, Kind::control, long_frame) == Status::ok);
    CHECK(c.enqueue(id, Kind::control, "e") == Status::ok);
    CHECK(c.enqueue(id, Kind::control, "f") == Status::busy);
    CHECK(c.counts().overflow == 2);
    CHECK(r.peer.output.empty());
    r.peer.chunk = 3;
    r.pump(220);
    REQUIRE(r.peer.output.size() > 15);
    CHECK(r.peer.output.substr(2, 4) != r.peer.output.substr(9, 4));
    for (auto s : {"a", "b", "c"}) {
        CHECK(r.take(2, s));
    }
    CHECK(r.take(1, long_frame));
    CHECK(r.take(1, "e"));
    CHECK(r.peer.output.empty());
    CHECK(c.enqueue(id, Kind::media, long_frame + "a", 1) == Status::invalid);
    r.app.entropy = false;
    CHECK(c.enqueue(id, Kind::control, "x") == Status::ok);
    r.pump();
    CHECK(r.peer.output.empty());
    CHECK(c.state() != State::ready);
}

TEST_CASE("crossed cancels purge turn data and preserve original budget") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    CHECK(c.enqueue(id, Kind::media, "a", 1) == Status::ok);
    CHECK(c.enqueue(id, Kind::control, "b", 1) == Status::ok);
    CHECK(c.enqueue(id, Kind::cancel, "cancel", 1, 0) == Status::ok);
    CHECK(c.enqueue(id, Kind::cancelled, "reply", 1, 0) == Status::ok);
    CHECK(c.enqueue(id, Kind::media, "late", 1) == Status::stale);
    r.pump();
    CHECK(r.take(1, "cancel"));
    CHECK(r.take(1, "reply"));
    CHECK(r.peer.output.empty());
    CHECK(c.next_due() == 1'000'000);
    r.peer.input = packet(129, "cancelled");
    r.pump();
    CHECK(c.next_due() == 20'000'000);
    CHECK(c.enqueue(id, Kind::media, "new", 2) == Status::ok);
    r.peer.blocked = true;
    r.pump();
    r.step(70'000);
    CHECK(c.enqueue(id, Kind::cancelled, "stop", 2, 0) == Status::cancelled);
    CHECK(r.peer.retired == id);
    r.peer.blocked = false;
    r.step(20'000);
    CHECK(r.peer.retired == id);
    CHECK(r.peer.closing.deadline.at.us == 100'000);
    CHECK(r.peer.aborts == 1);
    CHECK(c.counts().abort_failures == 0);
}

TEST_CASE("idle ping requires a matching timely pong even with traffic") {
    Robot r;
    r.ready();
    r.step(19'999'999);
    CHECK(r.peer.output.empty());
    r.peer.input = packet(130, "data");
    r.pump();
    r.step(19'999'999);
    CHECK(r.peer.output.empty());
    r.step(1);
    REQUIRE(r.peer.output.size() == 10);
    std::string challenge;
    for (std::size_t i = 2; i < 6; ++i) {
        challenge += static_cast<char>(r.peer.output[i] ^ r.peer.output[i + 4]);
    }
    CHECK(r.take(9, challenge));
    r.step(9'999'999);
    r.peer.input = packet(138, challenge);
    r.pump();
    r.step(20'000'000);
    REQUIRE(r.peer.output.size() == 10);
    r.peer.input = packet(138, challenge) + packet(130, "data");
    for (std::size_t i = 2; i < 6; ++i) {
        challenge[i - 2] = static_cast<char>(r.peer.output[i] ^ r.peer.output[i + 4]);
    }
    r.step(9'999'999);
    CHECK(r.client.state() == State::ready);
    r.peer.input = packet(138, challenge);
    r.step(1);
    CHECK(r.client.state() == State::waiting);
}

TEST_CASE("peer policy close stops and goodbye precedes normal close") {
    Robot r;
    r.ready();
    r.peer.input = packet(136, "\x03\xf0");
    r.pump();
    CHECK(r.take(8, "\x03\xf0"));
    CHECK(r.client.state() == State::denied);
    Robot other;
    other.ready();
    auto &c = other.client;
    CHECK(c.enqueue(c.generation(), Kind::goodbye, "bye") == Status::ok);
    CHECK(c.enqueue(c.generation(), Kind::control, "late") != Status::ok);
    other.pump();
    CHECK(other.take(1, "bye"));
    CHECK(other.take(8, "\x03\xe8"));
    CHECK(c.state() == State::off);
}

TEST_CASE("peer cancel fences before the writer selects another frame") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::media, "old", 1) == Status::ok);
    r.peer.input = packet(129, "cancel");
    r.pump();
    CHECK(r.peer.output.empty());
    CHECK(c.enqueue(id, Kind::control, "late", 1) == Status::stale);
    r.peer.blocked = true;
    r.step(75'000);
    REQUIRE(c.enqueue(id, Kind::cancelled, "reply", 1, 0) == Status::ok);
    r.pump();
    CHECK(r.peer.tx.request.deadline.at.us == 80'000);
    r.step(4'999);
    CHECK(c.state() == State::ready);
    r.step(1);
    CHECK(r.peer.retired == id);
    CHECK(r.peer.aborts == 1);
    CHECK(c.counts().abort_failures == 0);
}

TEST_CASE("full controls abort and peer ping precedes queued media") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::control, "a") == Status::ok);
    REQUIRE(c.enqueue(id, Kind::control, "b") == Status::ok);
    CHECK(c.enqueue(id, Kind::cancelled, "reply", 1, 0) == Status::busy);
    CHECK(r.peer.retired == id);
    Robot other;
    other.ready();
    REQUIRE(other.client.enqueue(other.client.generation(), Kind::media, "audio", 1) == Status::ok);
    other.peer.input = packet(137, "ping");
    other.pump();
    CHECK(other.take(10, "ping"));
    CHECK(other.take(2, "audio"));
}

TEST_CASE("cancel preserves a healthy committed write and purges the queue") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::media, "committed", 1) == Status::ok);
    REQUIRE(c.enqueue(id, Kind::media, "purge", 1) == Status::ok);
    r.peer.chunk = 1;
    r.pump(2);
    REQUIRE(r.peer.output.size() == 1);
    REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1, 0) == Status::ok);
    CHECK(c.next_due() == 80'000);
    r.pump(1);
    CHECK(r.peer.output.size() == 2);
    r.peer.chunk = send_capacity;
    CHECK(c.enqueue(id, Kind::media, "late", 1) == Status::stale);
    r.step(1'000);
    CHECK(c.state() == State::ready);
    CHECK(r.peer.aborts == 0);
    CHECK(r.take(2, "committed"));
    CHECK(r.take(1, "cancel"));
    CHECK(r.peer.output.empty());
    CHECK(c.next_due() == 1'001'000);
}

TEST_CASE("urgent behind session control prevents pong preemption") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::control, "session") == Status::ok);
    REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1, 0) == Status::ok);
    r.peer.input = packet(137, "probe");
    r.pump();
    CHECK(r.take(1, "session"));
    CHECK(r.take(1, "cancel"));
    CHECK(r.take(10, "probe"));
}

TEST_CASE("cancel withdraws staged turn data before any socket byte") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::media, "audio", 1) == Status::ok);
    r.pump(1);
    REQUIRE(r.peer.output.empty());
    REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1, 0) == Status::ok);
    r.step(1'000);
    CHECK(r.take(1, "cancel"));
    CHECK(r.peer.output.empty());
    CHECK(c.state() == State::ready);
    CHECK(r.peer.aborts == 0);
}

TEST_CASE("an unresolved turn loan is fenced before it can transmit") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    r.peer.blocked = true;
    REQUIRE(c.enqueue(id, Kind::control, "turn", 1) == Status::ok);
    r.pump();
    REQUIRE(r.peer.pool.loaned(r.peer.pool.buffer(0).handle));
    CHECK(c.enqueue(id, Kind::cancel, "cancel", 1, 0) == Status::cancelled);
    CHECK(r.peer.retired == id);
    r.peer.blocked = false;
    r.pump();
    CHECK(r.peer.output.empty());
    CHECK(c.state() == State::waiting);
    CHECK(r.peer.aborts == 1);
    CHECK(c.counts().abort_failures == 0);
}

TEST_CASE("a committed prefix still respects the original abort tier") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    r.peer.chunk = 1;
    REQUIRE(c.enqueue(id, Kind::media, "audio", 1) == Status::ok);
    r.pump(2);
    REQUIRE(r.peer.output.size() == 1);
    r.peer.blocked = true;
    r.step(50'000);
    REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1, 0) == Status::ok);
    CHECK(c.next_due() == 80'000);
    r.step(29'999);
    CHECK(c.state() == State::ready);
    r.step(1);
    CHECK(r.peer.retired == id);
    CHECK(r.peer.closing.deadline.at.us == 100'000);
}
