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
    r.step(55'000);
    REQUIRE(c.enqueue(id, Kind::cancelled, "reply", 1, 0) == Status::ok);
    r.pump();
    CHECK(r.peer.tx.request.deadline.at.us == 60'000);
    r.step(4'999);
    CHECK(c.state() == State::ready);
    r.step(1);
    CHECK(r.peer.retired == id);
    CHECK(r.peer.aborts == 1);
    CHECK(c.counts().abort_failures == 0);
}

TEST_CASE("full urgent slots abort and peer ping precedes queued media") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::cancel, "a", 1) == Status::ok);
    REQUIRE(c.enqueue(id, Kind::cancelled, "b", 1) == Status::ok);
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
    CHECK(c.next_due() == 60'000);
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
    CHECK(c.next_due() == 60'000);
    r.step(9'999);
    CHECK(c.state() == State::ready);
    r.step(1);
    CHECK(r.peer.retired == id);
    CHECK(r.peer.closing.deadline.at.us == 100'000);
}

TEST_CASE("withdrawn turn opener returns its IDs without a future cancel") {
    for (unsigned polls : {0U, 1U}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        auto id = c.generation();
        constexpr Bytes open = "listen_open 1 1";
        REQUIRE(c.enqueue(id, Kind::turn_open, open, 1, 0, 1) == Status::ok);
        REQUIRE(c.enqueue(id, Kind::media, "old", 1) == Status::ok);
        r.pump(polls);
        CHECK(r.app.committed == 0);
        REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1) == Status::ok);
        CHECK(r.app.withdrawn == 1);
        CHECK(r.app.opened_on == id);
        CHECK(r.app.opened_turn == 1);
        r.pump();
        CHECK(r.peer.output.empty());
        CHECK(c.next_due() == 20'000'000);
        REQUIRE(c.enqueue(id, Kind::turn_open, open, 1, 0, 1) == Status::ok);
        r.pump();
        CHECK(r.take(1, open));
        CHECK(r.app.committed == 1);
        CHECK(r.app.withdrawn == 1);
        CHECK(r.app.streams_withdrawn == 1);
        CHECK(r.app.streams_committed == 1);
        CHECK(r.peer.output.empty());
    }
}

TEST_CASE("one committed opener byte consumes the turn even before a reserved listen") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    CHECK(c.enqueue(id, Kind::turn_open, "wake_event") == Status::invalid);
    REQUIRE(c.enqueue(id, Kind::turn_open, "wake_event", 1) == Status::ok);
    REQUIRE(c.enqueue(id, Kind::stream_open, "listen_open", 1, 0, 1) == Status::ok);
    r.peer.chunk = 1;
    r.pump(2);
    REQUIRE(r.peer.output.size() == 1);
    CHECK(r.app.committed == 1);
    CHECK(r.app.opened_on == id);
    CHECK(r.app.opened_turn == 1);
    REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1) == Status::ok);
    r.pump(40);
    CHECK(r.take(1, "wake_event"));
    CHECK(r.take(1, "cancel"));
    CHECK(r.peer.output.empty());
    CHECK(r.app.withdrawn == 0);
    CHECK(r.app.committed == 1);
    CHECK(c.enqueue(id, Kind::turn_open, "reuse", 1) == Status::stale);
}

TEST_CASE("late acknowledgement never settles the turn inside HAL poll") {
    for (Time lag : {1U, 2U}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        REQUIRE(c.enqueue(c.generation(), Kind::cancel, "cancel", 1) == Status::ok);
        r.pump();
        r.peer.input = packet(129, "cancelled") + packet(129, "late");
        r.peer.before_delivery = lag;
        r.step(999'999);
        CHECK(r.app.acknowledgements == 0);
        CHECK(r.app.messages.empty());
        CHECK(c.state() == State::waiting);
        CHECK(r.peer.aborts == 1);
    }
}

TEST_CASE("fatal overload alongside upgrade defers without sending hello") {
    Robot r;
    r.begin();
    r.peer.output.clear();
    r.peer.input =
        std::string(upgrade) +
        packet(129, R"({"v":1,"type":"error","fatal":true,"retry_ms":45000,"code":"overload"})");
    r.pump();
    CHECK(r.take(8, "\x03\xf5"));
    CHECK(r.peer.output.empty());
    CHECK(r.client.state() == State::waiting);
    CHECK(r.client.retry_at() == 45'000'000);
    r.step(44'999'999);
    CHECK(r.peer.connects == 1);
    r.step(1);
    CHECK(r.peer.connects == 2);
}

TEST_CASE("early acknowledgement or nonfatal error never confirms hello") {
    for (Bytes text : {ack, Bytes{R"({"v":1,"type":"error","fatal":false,"code":"busy"})"}}) {
        Robot r;
        r.begin();
        r.peer.output.clear();
        r.peer.input = std::string(upgrade) + packet(129, text);
        r.pump();
        CHECK_FALSE(r.app.negotiated);
        CHECK(r.take(8, "\x03\xea"));
        CHECK(r.peer.output.empty());
        CHECK(r.client.state() == State::waiting);
    }
}

TEST_CASE("protocol close follows a progressing prefix and drops queued media") {
    Robot r;
    r.ready();
    auto &c = r.client;
    REQUIRE(c.enqueue(c.generation(), Kind::media, "audio", 1) == Status::ok);
    REQUIRE(c.enqueue(c.generation(), Kind::media, "drop", 1) == Status::ok);
    r.peer.chunk = 1;
    r.pump(2);
    REQUIRE(r.peer.output.size() == 1);
    r.peer.input = packet(131, "");
    r.pump(40);
    CHECK(r.take(2, "audio"));
    CHECK(r.take(8, "\x03\xea"));
    CHECK(r.peer.output.empty());
    CHECK(c.state() == State::waiting);
}

TEST_CASE("a stalled prefix cannot extend a protocol close flush") {
    Robot r;
    r.ready();
    auto &c = r.client;
    REQUIRE(c.enqueue(c.generation(), Kind::media, "audio", 1) == Status::ok);
    r.peer.chunk = 1;
    r.pump(2);
    r.peer.blocked = true;
    r.peer.input = packet(131, "");
    r.step(200'000);
    CHECK(c.state() == State::closing);
    CHECK(c.next_due() == 250'000);
    r.step(49'999);
    CHECK(r.peer.aborts == 0);
    r.step(1);
    CHECK(c.state() == State::waiting);
    CHECK(r.peer.aborts == 1);
    CHECK(r.peer.output.size() == 1);
}

TEST_CASE("a stale opener callback cannot commit a reused turn after reconnect") {
    Robot r;
    r.ready();
    auto &c = r.client;
    auto id = c.generation();
    r.peer.blocked = true;
    REQUIRE(c.enqueue(id, Kind::turn_open, "old", 1) == Status::ok);
    r.pump();
    auto old = r.peer.tx;
    REQUIRE(old.receiver.notify != nullptr);
    CHECK(c.enqueue(id, Kind::cancel, "cancel", 1) == Status::cancelled);
    r.peer.blocked = false;
    r.pump();
    CHECK(r.peer.output.empty());
    CHECK(r.app.withdrawn == 0);
    r.step(c.retry_at());
    r.ready();
    REQUIRE(c.generation() != id);
    REQUIRE(c.enqueue(c.generation(), Kind::turn_open, "new", 1) == Status::ok);
    r.peer.blocked = true;
    r.pump();
    old.receiver.notify(old.receiver.context,
                        {{old.request.operation, Status::ok}, old.buffer.handle, 1});
    r.pump(1);
    CHECK(r.app.committed == 0);
    r.peer.blocked = false;
    r.pump();
    CHECK(r.take(1, "new"));
    CHECK(r.app.committed == 1);
    CHECK(r.app.opened_on == c.generation());
}

TEST_CASE("endpoint withdraws only upload work before reply selection") {
    for (auto reason : {"endpoint", "timeout"}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        const auto id = c.generation();
        REQUIRE(c.enqueue(id, Kind::media, "audio", 1) == Status::ok);
        REQUIRE(c.enqueue(id, Kind::upload, "listen_close", 1) == Status::ok);
        REQUIRE(c.enqueue(id, Kind::control, "turn_status", 1) == Status::ok);
        r.peer.input = packet(129, reason);
        r.pump();
        CHECK(r.take(1, "turn_status"));
        CHECK(r.peer.output.empty());
        CHECK(c.next_due() == 20'000'000);
        CHECK(c.enqueue(id, Kind::media, "late", 1) == Status::stale);
        CHECK(c.enqueue(id, Kind::upload, "speech_end", 1) == Status::stale);
        CHECK(c.enqueue(id, Kind::control, "playout", 1) == Status::ok);
        r.pump();
        CHECK(r.take(1, "playout"));
        CHECK(c.enqueue(id, Kind::media, "next", 2) == Status::ok);
        CHECK(r.peer.aborts == 0);
    }
}

TEST_CASE("endpoint respects committed prefixes and fences an unresolved upload") {
    for (bool prefix : {false, true}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        REQUIRE(c.enqueue(c.generation(), Kind::media, "audio", 1) == Status::ok);
        REQUIRE(c.enqueue(c.generation(), Kind::upload, "silence", 1) == Status::ok);
        r.peer.chunk = 1;
        r.peer.blocked = !prefix;
        r.pump(2);
        r.peer.blocked = true;
        r.peer.chunk = send_capacity;
        r.peer.input = packet(129, "endpoint");
        r.pump();
        r.peer.blocked = false;
        r.pump();
        if (prefix) {
            CHECK(r.take(2, "audio"));
            CHECK(c.state() == State::ready);
        } else {
            CHECK(r.peer.aborts == 1);
            CHECK(c.state() == State::waiting);
        }
        CHECK(r.peer.output.empty());
    }
}

TEST_CASE("reserved listen resolves the stream separately from the turn") {
    for (unsigned polls : {0U, 1U, 2U}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        const auto id = c.generation();
        REQUIRE(c.enqueue(id, Kind::turn_open, "wake_event", 1) == Status::ok);
        r.pump();
        REQUIRE(r.take(1, "wake_event"));
        REQUIRE(r.app.committed == 1);
        CHECK(c.enqueue(id, Kind::stream_open, "bad", 1, 0, 2) == Status::invalid);
        REQUIRE(c.enqueue(id, Kind::stream_open, "listen_open", 1, 0, 1) == Status::ok);
        r.peer.chunk = 1;
        r.pump(polls);
        const bool prefix = polls == 2;
        CHECK(r.app.streams_committed == unsigned(prefix));
        REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1) == Status::ok);
        CHECK(r.app.streams_withdrawn == unsigned(!prefix));
        CHECK(r.app.stream_socket == id);
        CHECK(r.app.stream_turn == 1);
        CHECK(r.app.stream_id == 1);
        r.pump(50);
        if (prefix) {
            CHECK(r.take(1, "listen_open"));
        }
        CHECK(r.take(1, "cancel"));
        CHECK(r.peer.output.empty());
        CHECK(r.app.committed == 1);
        CHECK(r.app.withdrawn == 0);
        CHECK(r.app.streams_committed + r.app.streams_withdrawn == 1);
    }
}

TEST_CASE("sixty millisecond upload cap includes staged blocked and partial frames") {
    for (unsigned polls : {1U, 2U, 3U}) {
        Robot r;
        r.begin();
        r.peer.input = upgrade;
        r.pump();
        std::string fallback(ack);
        fallback.replace(fallback.find("20"), 2, "60");
        r.peer.input = packet(129, fallback);
        r.pump();
        auto &c = r.client;
        REQUIRE(c.state() == State::ready);
        r.peer.output.clear();
        const auto id = c.generation();
        REQUIRE(c.enqueue(id, Kind::media, "first", 1) == Status::ok);
        r.peer.blocked = polls == 2;
        r.peer.chunk = 1;
        r.pump(polls);
        CHECK(c.enqueue(id, Kind::media, "second", 1) == Status::ok);
        CHECK(c.enqueue(id, Kind::media, "third", 1) == Status::ok);
        CHECK(c.enqueue(id, Kind::media, "fourth", 1) == Status::busy);
        CHECK(c.counts().overflow == 1);
        CHECK(c.enqueue(id, Kind::control, "control") == Status::ok);
        r.peer.blocked = false;
        r.peer.chunk = send_capacity;
        r.pump(10);
        CHECK(r.take(2, "first"));
        CHECK(r.take(2, "second"));
        CHECK(r.take(2, "third"));
        CHECK(r.take(1, "control"));
        CHECK(r.peer.output.empty());
        CHECK(c.enqueue(id, Kind::media, "next", 1) == Status::ok);
    }
}
