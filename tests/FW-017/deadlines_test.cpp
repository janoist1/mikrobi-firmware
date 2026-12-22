#include "peer.hpp"

#include <doctest.h>

using namespace fixture;

TEST_CASE("same poll cancelled must follow the final cancel byte") {
    for (bool write_first : {false, true}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        REQUIRE(c.enqueue(c.generation(), Kind::cancel, "cancel", 1) == Status::ok);
        r.peer.chunk = 1;
        r.pump(2);
        REQUIRE(r.peer.output.size() == 1);
        r.peer.chunk = send_capacity;
        r.peer.input = packet(129, "cancelled");
        r.peer.write_first = write_first;
        r.step(50'000);
        REQUIRE(r.take(1, "cancel"));
        CHECK(r.app.acknowledgements == unsigned(write_first));
        CHECK(c.next_due() == (write_first ? 20'050'000 : 1'050'000));
        r.step(999'999);
        CHECK(c.state() == State::ready);
        r.step(1);
        CHECK(c.state() == (write_first ? State::ready : State::waiting));
    }
}

TEST_CASE("premature cancelled leaves a later acknowledgement eligible") {
    Robot r;
    r.ready();
    auto &c = r.client;
    r.peer.blocked = true;
    REQUIRE(c.enqueue(c.generation(), Kind::cancel, "cancel", 1) == Status::ok);
    r.pump();
    r.peer.input = packet(129, "cancelled");
    r.pump();
    CHECK(r.app.acknowledgements == 0);
    r.peer.blocked = false;
    r.peer.input = packet(129, "cancelled");
    r.pump();
    CHECK(r.app.acknowledgements == 0);
    CHECK(c.next_due() == 1'000'000);
    r.peer.input = packet(129, "cancelled");
    r.step(999'999);
    CHECK(r.app.acknowledgements == 1);
    r.step(1);
    CHECK(c.state() == State::ready);
}

namespace {
void wait_for_hello_ack(Robot &r) {
    r.begin();
    r.peer.input = upgrade;
    r.pump();
    REQUIRE(r.client.state() == State::hello);
    r.peer.output.clear();
    r.step(4'999'999);
    CHECK(r.peer.output.empty());
    CHECK(r.app.power);
    CHECK(r.client.next_due() == 5'000'000);
}
} // namespace

TEST_CASE("hello expiry sends 1002 after the full window before retry") {
    Robot unanswered;
    wait_for_hello_ack(unanswered);
    unanswered.step(1);
    CHECK(unanswered.take(8, "\x03\xea"));
    CHECK(unanswered.client.state() == State::waiting);

    for (auto status : {Status::ok, Status::timed_out}) {
        Robot r;
        wait_for_hello_ack(r);
        // The receive can cross expiry inside the HAL poll.
        r.peer.input = packet(129, ack);
        r.peer.read_status = status;
        r.peer.before_delivery = 1;
        r.pump();
        CHECK_FALSE(r.app.negotiated);
        CHECK(r.take(8, "\x03\xea"));
        CHECK(r.peer.output.empty());
        CHECK(r.client.state() == State::waiting);
        CHECK(r.peer.aborts == 1);
    }
}

TEST_CASE("unanswered hello has a bounded close flush") {
    Robot r;
    wait_for_hello_ack(r);
    r.peer.blocked = true;
    r.step(1);
    CHECK_FALSE(r.app.power);
    CHECK(r.client.state() == State::closing);
    CHECK(r.client.next_due() == 5'250'000);
    CHECK(r.peer.tx.request.deadline.at.us == 5'250'000);
    r.step(249'999);
    CHECK(r.peer.aborts == 0);
    r.step(1);
    CHECK(r.peer.aborts == 1);
    CHECK(r.client.state() == State::waiting);
}
