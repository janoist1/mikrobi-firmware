#include <doctest.h>

#include "radio.hpp"

using namespace mikrobi::test;

TEST_CASE("the link joins, names each connection and goes off on request") {
    Station s;
    CHECK(s.link.next_due() == UINT64_MAX);
    REQUIRE(s.link.start());
    CHECK(s.radio.joined.empty()); // Only poll acts.
    s.link.poll();
    CHECK(s.link.state() == State::joining);
    CHECK(s.link.online() == 0);
    s.connect();
    const auto first = s.link.online();
    CHECK(first != 0);
    CHECK(s.link.next_due() == UINT64_MAX);
    s.say(Kind::down, Loss::lost);
    CHECK(s.link.online() == 0);
    CHECK(s.link.last_loss() == Loss::lost);
    s.sleep();
    s.connect();
    CHECK(s.link.online() != 0);
    CHECK(s.link.online() != first);
    s.link.stop();
    CHECK(s.link.state() == State::leaving);
    CHECK(s.link.online() == 0);
    CHECK(s.radio.restarts == 1);
    s.say(Kind::down, Loss::lost);
    CHECK(s.link.state() == State::leaving);
    s.say(Kind::stopped);
    CHECK(s.link.state() == State::off);
    CHECK(s.link.last_loss() == Loss::none); // We ended it, not the radio.
    s.pass(100'000'000);
    CHECK(s.radio.joined.size() == 2);
}

TEST_CASE("without a saved network nothing starts") {
    Station s({});
    CHECK_FALSE(s.link.start());
    s.pass(1);
    CHECK(s.link.state() == State::off);
    CHECK(s.radio.joined.empty());
}

TEST_CASE("the wait doubles up to its limit with jitter and never disappears") {
    for (const bool most : {false, true}) {
        CAPTURE(most);
        Station s;
        s.link.start();
        s.link.poll();
        for (const std::uint64_t window : {1U, 2U, 4U, 8U, 16U, 30U, 30U}) {
            const auto half = window * 500'000;
            s.radio.roll = static_cast<std::uint32_t>(most ? half : 0);
            const auto tries = s.radio.joined.size();
            s.say(Kind::down, Loss::refused);
            CHECK(s.link.state() == State::waiting);
            const auto due = s.link.next_due() - s.clock.now().us;
            CHECK(due == (most ? 2 * half : half));
            s.pass(due - 1);
            CHECK(s.radio.joined.size() == tries);
            s.pass(1);
            CHECK(s.radio.joined.size() == tries + 1);
        }
    }
}

TEST_CASE("only a connection that held resets the wait") {
    for (const bool stable : {false, true}) {
        CAPTURE(stable);
        Station s;
        s.go_online();
        s.say(Kind::down, Loss::lost);
        CHECK(s.sleep() == 500'000);
        s.connect();
        s.pass(Owner::stable_us - (stable ? 0 : 1));
        s.say(Kind::down, Loss::lost);
        CHECK(s.sleep() == (stable ? 500'000 : 1'000'000));
    }
}

TEST_CASE("saved networks take turns and the wait comes after a full round") {
    Station s({"a", "b", "c"});
    s.link.start();
    s.link.poll();
    s.say(Kind::down, Loss::not_found); // The next one follows at once.
    s.say(Kind::down, Loss::refused);
    CHECK(s.radio.joined.size() == 3);
    s.say(Kind::down, Loss::not_found);
    CHECK(s.sleep() == 500'000);
    s.say(Kind::down, Loss::not_found);
    // The lost network comes first again, and its failure starts a new round.
    s.connect();
    s.say(Kind::down, Loss::lost);
    CHECK(s.sleep() == 1'000'000);
    CHECK(s.radio.joined == std::vector<std::string>{"a", "b", "c", "a", "b", "b"});
    s.say(Kind::down, Loss::not_found);
    CHECK(s.radio.joined.back() == "c");
}

TEST_CASE("an address that overtook the end of its attempt is not the next one's") {
    Station s({"a", "b"});
    s.link.start();
    s.link.poll();
    s.say(Kind::associated);
    s.say(Kind::down, Loss::lost);
    REQUIRE(s.radio.joined.size() == 2);
    s.say(Kind::address);
    CHECK(s.link.state() == State::joining);
    s.connect();
    CHECK(s.link.online() != 0);
}

TEST_CASE("a late end of the old attempt cannot reach the next one") {
    Station s;
    s.link.start();
    s.link.poll();
    s.pass(Owner::join_limit_us - 1);
    CHECK(s.link.state() == State::joining);
    s.pass(1);
    CHECK(s.link.state() == State::leaving);
    CHECK(s.link.last_loss() == Loss::no_address);
    CHECK(s.radio.restarts == 1);
    s.connect(); // Too late.
    CHECK(s.link.state() == State::leaving);
    s.link.stop();
    s.link.start(); // The latest wish counts, without a second attempt beside the first.
    CHECK(s.radio.restarts == 1);
    // Without the stopped event the radio restarts again, and nothing else starts.
    for (int restarts = 1; restarts < 4; ++restarts) {
        s.pass(Owner::leave_limit_us - 1);
        CHECK(s.radio.restarts == restarts);
        s.pass(1);
        CHECK(s.radio.restarts == restarts + 1);
        CHECK(s.link.state() == State::leaving);
    }
    s.say(Kind::down, Loss::lost);
    CHECK(s.link.state() == State::leaving);
    CHECK(s.radio.joined.size() == 1);
    s.say(Kind::stopped);
    CHECK(s.link.state() == State::waiting);
    CHECK(s.link.last_loss() == Loss::no_address);
    s.sleep();
    CHECK(s.radio.joined.size() == 2);
    s.say(Kind::stopped); // Of the repeated restart.
    s.connect();
    CHECK(s.link.online() != 0);
}

TEST_CASE("a withdrawn address, lost events and a failing driver restart the radio") {
    Station s;
    s.go_online();
    s.say(Kind::address_lost);
    CHECK(s.link.state() == State::leaving);
    CHECK(s.link.last_loss() == Loss::no_address);
    s.say(Kind::stopped);
    s.sleep();
    s.say(Kind::overrun);
    CHECK(s.link.state() == State::leaving);
    CHECK(s.link.last_loss() == Loss::driver);
    CHECK(s.radio.restarts == 2);
    // The station may still be associated when the driver refuses.
    s.radio.accepts = false;
    s.say(Kind::stopped);
    s.sleep();
    CHECK(s.link.state() == State::leaving);
    CHECK(s.link.last_loss() == Loss::driver);
    CHECK(s.radio.restarts == 3);
    s.say(Kind::stopped);
    CHECK(s.link.next_due() > s.clock.now().us); // No busy loop on a broken driver.
    s.link.stop();
    CHECK(s.link.state() == State::off);
}
