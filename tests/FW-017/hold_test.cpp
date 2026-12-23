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
    CHECK(r.app.offers > 1); // Offered again on every poll, not dropped.
    r.app.full = false;
    r.pump();
    CHECK(r.app.messages == std::vector<std::string>{"end", "one"});
}

TEST_CASE("what waited keeps the time of its read") {
    Robot r;
    r.ready();
    r.app.full = true;
    r.peer.input = packet(130, "one") + packet(129, "end");
    r.pump();
    const auto read = r.client.received_at();
    r.step(300'000);
    r.app.full = false;
    r.pump();
    CHECK(r.app.messages == std::vector<std::string>{"one", "end"});
    CHECK(r.client.received_at() == read);
}

TEST_CASE("a peer cancel behind a held message fences at once") {
    for (const auto &cancel :
         {packet(129, "cancel"), packet(1, "can") + packet(137, "p") + packet(128, "cel")}) {
        Robot r;
        r.ready();
        r.app.full = true;
        r.peer.input = packet(130, "one") + packet(130, "two") + cancel + packet(129, "end");
        REQUIRE(r.client.enqueue(r.client.generation(), Kind::control, "text", 1) == Status::ok);
        r.peer.blocked = true;
        r.client.poll();
        r.client.poll();
        CHECK(r.app.cancels == 1);
        CHECK(r.client.received_at() == r.peer.clock.now().us);
        // The rest follows in order, and the cancel only once.
        CHECK(r.app.messages == std::vector<std::string>{"one", "two", "end"});
        CHECK(r.client.enqueue(r.client.generation(), Kind::control, "text", 1) == Status::stale);
    }
}

TEST_CASE("the budget of a peer cancel behind a held message starts with its read") {
    Robot r;
    r.ready();
    r.app.full = true;
    r.peer.input = packet(130, "one") + packet(129, "cancel");
    r.pump();
    const auto read = r.client.received_at();
    CHECK(r.client.state() == State::ready);
    CHECK(r.client.next_due() < read + 100'000);
    SUBCASE("answered") {
        REQUIRE(r.client.enqueue(r.client.generation(), Kind::cancelled, "done", 1, read) ==
                Status::ok);
        r.pump();
        CHECK(r.take(1, "done"));
        r.step(100'000);
        CHECK(r.client.state() == State::ready);
    }
    SUBCASE("not answered") {
        r.step(100'000);
        CHECK(r.client.state() != State::ready);
    }
}

TEST_CASE("a pong behind a held message counts from its read") {
    Robot r;
    r.ready();
    std::string challenge;
    for (int i = 0; i < 4; ++i) {
        challenge += static_cast<char>(r.app.seed + i);
    }
    r.step(20'000'000);
    REQUIRE(r.take(9, challenge));
    r.step(9'950'000);
    r.app.full = true;
    r.peer.input = packet(130, "one") + packet(138, challenge) + packet(129, "end");
    r.pump();
    r.step(60'000);
    CHECK(r.client.state() == State::ready);
    r.app.full = false;
    r.pump();
    CHECK(r.app.messages == std::vector<std::string>{"one", "end"});
}

TEST_CASE("an answer read before its cancel was written settles nothing") {
    Robot r;
    r.ready();
    r.app.full = true;
    r.peer.input = packet(130, "one") + packet(129, "cancelled") + packet(130, "two");
    r.pump();
    CHECK(r.app.messages.empty());
    r.step(10'000);
    REQUIRE(r.client.enqueue(r.client.generation(), Kind::cancel, "stop", 1,
                             r.peer.clock.now().us) == Status::ok);
    r.pump();
    REQUIRE(r.take(1, "stop"));
    r.app.full = false;
    r.pump();
    CHECK(r.app.acknowledgements == 0);
    r.step(999'999);
    CHECK(r.client.state() == State::ready);
    r.step(1);
    CHECK(r.client.state() != State::ready); // The real answer never came.
}

TEST_CASE("nothing is held while a cancel waits for its answer") {
    Robot r;
    r.ready();
    REQUIRE(r.client.enqueue(r.client.generation(), Kind::cancel, "stop", 1,
                             r.peer.clock.now().us) == Status::ok);
    r.pump();
    REQUIRE(r.take(1, "stop"));
    r.app.full = true;
    r.step(900'000);
    r.peer.input = packet(130, "one") + packet(129, "cancelled");
    r.pump();
    r.step(200'000);
    CHECK(r.app.acknowledgements == 1);
    CHECK(r.client.state() == State::ready);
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
    const auto offers = r.app.offers;
    r.client.poll();
    CHECK(r.app.offers == offers + 1); // Still the first message.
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

TEST_CASE("a failed write behind a held message cannot hide the verdict of the peer") {
    const auto error = [](const char *rest) {
        return packet(129, std::string(R"({"v":1,"type":"error","fatal":true,"code":)") + rest);
    };
    const auto policy = packet(136, "\x03\xf0");
    const auto overload = error(R"("overload","retry_ms":90000})");
    struct Case {
        std::string behind;
        State state;
        Time least; // Until the next attempt.
    };
    for (const auto &item :
         {Case{policy, State::denied, 0}, Case{error(R"("policy"})"), State::denied, 0},
          Case{overload + packet(136, "\x03\xf5"), State::waiting, 90'000'000},
          Case{packet(130, "two") + packet(129, "end") + policy, State::denied, 0},
          Case{packet(129, "end") + packet(136, "\x03\xe8"), State::waiting, 500'000},
          Case{packet(131, "") + policy, State::waiting, 500'000}}) {
        for (const std::string way : {"completion", "prefix", "submission"}) {
            CAPTURE(item.behind.size());
            CAPTURE(way);
            Robot r;
            r.ready();
            r.app.full = true;
            r.peer.input = packet(130, "one") + item.behind;
            r.pump();
            REQUIRE(r.client.state() == State::ready);
            REQUIRE(r.client.enqueue(r.client.generation(), Kind::control, "report") == Status::ok);
            if (way == "prefix") {
                r.peer.write_chunk = 1;
                r.pump(2);
                REQUIRE_FALSE(r.peer.output.empty());
            }
            if (way == "submission") {
                r.peer.admission = Status::disconnected;
            } else {
                r.peer.write_status = Status::disconnected;
            }
            const auto failed = r.peer.clock.now().us;
            r.pump();
            CHECK(r.client.state() == item.state);
            CHECK(r.client.retry_at() >= (item.least ? failed + item.least : 0));
            CHECK(r.peer.aborts == 1);
            CHECK(r.app.messages.empty()); // The turn is lost. Only the verdict counts.
        }
    }
}
