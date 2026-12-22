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

TEST_CASE("stalled hello write leaves no stream for a close frame") {
    Robot r;
    r.begin();
    r.peer.output.clear();
    r.peer.blocked = true;
    r.peer.input = upgrade;
    r.pump();
    r.step(4'999'999);
    CHECK(r.client.state() == State::hello);
    CHECK(r.peer.aborts == 0);
    r.step(1);
    CHECK(r.peer.output.empty());
    CHECK(r.peer.aborts == 1);
    CHECK(r.client.state() == State::waiting);
}

TEST_CASE("same poll pong must follow the final ping byte") {
    for (bool write_first : {false, true}) {
        Robot r;
        r.ready();
        r.peer.blocked = true;
        std::string challenge;
        for (int i = 0; i < 4; ++i) {
            challenge += static_cast<char>(r.app.seed + i);
        }
        r.step(20'000'000);
        r.peer.blocked = false;
        r.peer.write_first = write_first;
        r.peer.input = packet(138, challenge);
        r.pump();
        CHECK(r.take(9, challenge));
        CHECK(r.client.next_due() == (write_first ? 40'000'000 : 30'000'000));
    }
}

TEST_CASE("input ahead of a write callback never withdraws bytes on the wire") {
    for (Bytes event : {"cancel", "endpoint"}) {
        for (auto status : {Status::ok, Status::disconnected}) {
            for (std::uint32_t chunk : {std::uint32_t{1}, std::uint32_t{send_capacity}}) {
                Robot r;
                r.ready();
                auto &c = r.client;
                const auto id = c.generation();
                REQUIRE(c.enqueue(id, Kind::turn_open, "wake_event", 1) == Status::ok);
                r.pump();
                REQUIRE(r.take(1, "wake_event"));
                r.peer.blocked = true;
                REQUIRE(c.enqueue(id, Kind::stream_open, "listen_open", 1, 0, 1) == Status::ok);
                r.pump();
                r.peer.input = packet(129, event);
                r.peer.write_status = status;
                r.peer.chunk = send_capacity;
                r.peer.blocked = false;
                // Limit only the write. The whole event arrives in front of it.
                r.peer.write_chunk = chunk;
                r.pump(40);
                const bool ok = status == Status::ok;
                CHECK(r.app.streams_withdrawn == 0);
                CHECK(r.app.streams_committed == unsigned(ok));
                CHECK(r.peer.aborts == unsigned(!ok));
                CHECK(c.state() == (ok ? State::ready : State::waiting));
                if (ok) {
                    CHECK(r.take(1, "listen_open"));
                    CHECK(r.peer.output.empty());
                }
            }
        }
    }
}

TEST_CASE("goodbye never reconnects when the peer closes or the write fails") {
    for (bool write_first : {false, true}) {
        for (auto status : {Status::ok, Status::disconnected}) {
            Robot r;
            r.ready();
            auto &c = r.client;
            r.peer.blocked = true;
            REQUIRE(c.enqueue(c.generation(), Kind::goodbye, "bye") == Status::ok);
            r.pump();
            r.peer.input = packet(136, "\x03\xe8");
            r.peer.write_first = write_first;
            r.peer.write_status = status;
            r.peer.blocked = false;
            r.pump();
            CHECK(c.state() == State::off);
            if (status == Status::ok) {
                CHECK(r.take(1, "bye"));
                CHECK(r.take(8, "\x03\xe8"));
            }
            r.step(60'000'000);
            CHECK(r.peer.connects == 1);
        }
    }
}

TEST_CASE("written controls are reported once in callback order") {
    for (bool write_first : {false, true}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        const auto id = c.generation();
        r.peer.blocked = true;
        REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1) == Status::ok);
        r.pump();
        r.peer.blocked = false;
        r.peer.write_first = write_first;
        r.peer.input = packet(129, "cancelled");
        r.peer.before_delivery = 1'000;
        // The poll returns later than the callback that it reports.
        r.peer.after_delivery = 2'000;
        r.step(10'000);
        // The fixture counts an answer only if the receipt came first.
        CHECK(r.app.acknowledgements == unsigned(write_first));
        REQUIRE(r.app.receipts.size() == 1);
        CHECK(r.app.receipts[0].socket == id);
        CHECK(r.app.receipts[0].kind == Kind::cancel);
        CHECK(r.app.receipts[0].turn == 1);
        CHECK(r.app.receipts[0].completed == 11'000);
    }
}

TEST_CASE("blocked and partial controls are reported at their last byte") {
    Robot r;
    r.ready();
    auto &c = r.client;
    const auto id = c.generation();
    REQUIRE(c.enqueue(id, Kind::control, "session") == Status::ok);
    REQUIRE(c.enqueue(id, Kind::cancel, "cancel", 1) == Status::ok);
    r.pump();
    REQUIRE(r.app.receipts.size() == 1);
    REQUIRE(c.enqueue(id, Kind::cancelled, "reply", 1) == Status::ok);
    r.peer.blocked = true;
    r.step(10'000);
    CHECK(r.app.receipts.size() == 1);
    r.peer.blocked = false;
    r.peer.chunk = 5;
    r.pump(1);
    r.peer.blocked = true;
    r.step(10'000);
    CHECK(r.app.receipts.size() == 1);
    r.peer.blocked = false;
    r.peer.chunk = send_capacity;
    r.step(10'000);
    REQUIRE(r.app.receipts.size() == 2);
    CHECK(r.app.receipts[1].socket == id);
    CHECK(r.app.receipts[1].kind == Kind::cancelled);
    CHECK(r.app.receipts[1].turn == 1);
    CHECK(r.app.receipts[1].completed == 30'000);
}

TEST_CASE("a fence before the write callback leaves no written receipt") {
    enum class End { abort, read_failure, peer_close, write_failure };
    for (auto end : {End::abort, End::read_failure, End::peer_close, End::write_failure}) {
        Robot r;
        r.ready();
        auto &c = r.client;
        r.peer.blocked = true;
        REQUIRE(c.enqueue(c.generation(), Kind::cancel, "cancel", 1) == Status::ok);
        r.pump();
        const auto old = r.peer.tx;
        REQUIRE(old.receiver.notify != nullptr);
        if (end == End::abort) {
            c.abort(c.generation(), 0);
        } else if (end == End::write_failure) {
            r.peer.write_status = Status::disconnected;
        } else {
            // Input is delivered ahead of a write that completes in the same poll.
            r.peer.input = packet(136, "\x03\xe8");
            r.peer.read_status = end == End::peer_close ? Status::ok : Status::disconnected;
        }
        r.peer.blocked = false;
        r.pump();
        CHECK(c.state() == State::waiting);
        CHECK(r.app.receipts.empty());
        r.peer.write_status = r.peer.read_status = Status::ok;
        r.step(c.retry_at() - r.peer.clock.now().us);
        r.ready();
        old.receiver.notify(old.receiver.context,
                            {{old.request.operation, Status::ok}, old.buffer.handle, 1});
        r.pump();
        CHECK(r.app.receipts.empty());
    }
    // A withdrawn opener needs no cancel, so there is nothing to report.
    Robot r;
    r.ready();
    const auto id = r.client.generation();
    REQUIRE(r.client.enqueue(id, Kind::turn_open, "listen_open", 1, 0, 1) == Status::ok);
    REQUIRE(r.client.enqueue(id, Kind::cancel, "cancel", 1) == Status::ok);
    r.pump();
    CHECK(r.app.withdrawn == 1);
    CHECK(r.app.receipts.empty());
}
