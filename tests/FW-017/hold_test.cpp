#include "peer.hpp"
using namespace fixture;

TEST_CASE("a held message stops the reader and keeps the order behind it") {
    Robot r;
    r.ready();
    r.app.full = true;
    r.peer.input = packet(130, "one") + packet(130, "two") + packet(137, "p") + packet(129, "end");
    r.pump();
    CHECK(r.app.messages.empty());
    r.peer.input = packet(130, "three");
    r.pump();
    CHECK_FALSE(r.peer.input.empty()); // Nothing more is read.
    // The writer does not wait for the reader.
    REQUIRE(r.client.enqueue(r.client.generation(), Kind::control, "report") == Status::ok);
    r.pump();
    CHECK(r.take(1, "report"));
    CHECK(r.peer.output.empty());

    r.step(30'000);
    r.app.full = false;
    r.pump();
    CHECK(r.app.messages == std::vector<std::string>{"one", "two", "end", "three"});
    CHECK(r.take(10, "p"));
}

TEST_CASE("text and controls ahead of a held message pass") {
    Robot r;
    r.ready();
    r.app.full = true;
    r.peer.input = packet(129, "end") + packet(137, "p") + packet(130, "one");
    r.pump();
    CHECK(r.app.messages == std::vector<std::string>{"end"});
    CHECK(r.take(10, "p"));
}

TEST_CASE("what waited is received when its turn comes") {
    Robot r;
    r.ready();
    r.app.full = true;
    r.peer.input = packet(130, "one") + packet(129, "cancel");
    r.pump();
    const auto read = r.client.received_at();
    r.step(300'000);
    CHECK(r.client.state() == State::ready);
    r.app.full = false;
    r.pump();
    CHECK(r.client.received_at() == read + 300'000);
    // The abort budget of the peer cancel starts here, not 300 ms ago.
    CHECK(r.client.state() == State::ready);
    REQUIRE(r.client.enqueue(r.client.generation(), Kind::cancelled, "done", 1,
                             r.client.received_at()) == Status::ok);
    r.pump();
    CHECK(r.take(1, "done"));
}

TEST_CASE("a close behind a held message is handled after it") {
    Robot r;
    r.ready();
    r.app.full = true;
    r.peer.input = packet(130, "one") + packet(136, "\x03\xe8");
    r.pump();
    CHECK(r.client.state() == State::ready);
    r.app.full = false;
    r.pump();
    CHECK(r.app.messages == std::vector<std::string>{"one"});
    CHECK(r.client.state() == State::waiting);
}

TEST_CASE("an endless hold ends with the pong and leaves nothing for the next session") {
    Robot r;
    r.ready();
    r.app.full = true;
    r.peer.input = packet(130, "one") + packet(130, "two");
    r.pump();
    r.step(20'000'000);
    CHECK(r.client.state() == State::ready);
    r.step(10'000'000);
    CHECK(r.client.state() != State::ready);
    r.app.full = false;
    r.peer.input.clear();
    r.step(1'000'000);
    r.peer.input = upgrade;
    r.pump();
    r.peer.input = packet(129, ack);
    r.pump();
    CHECK(r.client.state() == State::ready);
    CHECK(r.app.messages.empty());
}
