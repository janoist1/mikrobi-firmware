#include <doctest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "buffer_pool.hpp"
#include "clocks.hpp"
#include "mikrobi/update/http_get.hpp"
#include "tls_network.hpp"
#include "tls_peer.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using hal::Status;
using update::Fetch;
using update::HttpGet;
using Step = Fetch::Step;

namespace {
struct TestClock final : hal::MonotonicClock {
    hal::MonotonicTime now() const noexcept override { return {us}; }
    std::uint64_t us = 1'000;
};

// A port with a server on the other side that answers in pieces of a given size. It checks that
// each connection has a newer generation and that nothing is asked of a closed one.
struct FakeNetwork final : hal::Network {
    FakeNetwork(host::BufferPool &buffers, const TestClock &time) : pool(buffers), clock(time) {}

    Status connect(hal::Request request, const hal::TlsEndpoint &,
                   hal::Receiver<hal::ConnectResult> receiver) noexcept override {
        CHECK_FALSE(open);
        CHECK(request.operation.generation.value > newest);
        newest = generation = request.operation.generation.value;
        ++connects;
        open = refuse == Status::ok;
        sent.clear();
        waiting.push_back([=] {
            hal::ConnectResult result;
            result.result = {request.operation, refuse};
            receiver.notify(receiver.context, result);
        });
        return Status::ok;
    }
    Status send(hal::Request request, hal::Buffer input,
                hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        CHECK(open);
        const auto size = std::min<std::uint32_t>(input.bytes, piece);
        sent.append(reinterpret_cast<const char *>(pool.core_data(input.handle)), size);
        waiting.push_back([=] {
            receiver.notify(receiver.context,
                            {{request.operation, Status::ok}, input.handle, size});
        });
        return Status::ok;
    }
    Status receive(hal::Request request, hal::Buffer output,
                   hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        CHECK(open);
        reading = Read{request, output, receiver};
        return Status::ok;
    }
    Status abort(hal::Request request, hal::Generation through,
                 hal::Receiver<hal::Completion> receiver) noexcept override {
        CHECK(request.operation.generation.value > through.value);
        newest = request.operation.generation.value;
        open = false;
        waiting.push_back(
            [=] { receiver.notify(receiver.context, {request.operation, Status::ok}); });
        return Status::ok;
    }
    void cancel(hal::Generation) noexcept override {
        if (reading) {
            finish(Status::cancelled, 0);
        }
    }
    void poll() noexcept override {
        auto now = std::move(waiting);
        waiting.clear();
        for (const auto &call : now) {
            call();
        }
        if (!reading || !open) {
            return;
        }
        if (reading->request.deadline.expired(clock.now())) {
            finish(Status::timed_out, 0);
        } else if (!answer.empty()) {
            const auto size =
                std::min({answer.size(), std::size_t{piece}, std::size_t{reading->buffer.bytes}});
            std::memcpy(pool.core_data(reading->buffer.handle), answer.data(), size);
            answer.erase(0, size);
            finish(Status::ok, static_cast<std::uint32_t>(size));
        } else if (hangs_up) {
            finish(Status::disconnected, 0);
        }
    }
    void finish(Status status, std::uint32_t bytes) {
        const auto read = *reading;
        reading.reset();
        waiting.push_back([=] {
            read.receiver.notify(read.receiver.context,
                                 {{read.request.operation, status}, read.buffer.handle, bytes});
        });
    }

    struct Read {
        hal::Request request;
        hal::Buffer buffer;
        hal::Receiver<hal::BufferCompletion> receiver;
    };
    host::BufferPool &pool;
    const TestClock &clock;
    std::vector<std::function<void()>> waiting;
    std::optional<Read> reading;
    std::string sent, answer;
    std::uint32_t piece = 7;
    Status refuse = Status::ok;
    bool open = false, hangs_up = false;
    std::uint64_t generation = 0, newest = 0;
    int connects = 0;
};

hal::TlsEndpoint endpoint(std::uint16_t port) {
    hal::TlsEndpoint out;
    std::strcpy(out.host.data(), "robot.test");
    out.port = port;
    return out;
}

struct Rig {
    explicit Rig(std::string_view bearer = "synthetic-token", std::uint16_t port = 443)
        : get(network, clock, endpoint(port), bearer, slot(0), slot(1)) {}
    HttpGet::Slot slot(std::uint16_t index) {
        const auto buffer = pool.buffer(index);
        return {buffer, pool.core_data(buffer.handle)};
    }
    // Until the end or until nothing happens any more.
    Step run(std::size_t capacity = 5) {
        std::vector<std::uint8_t> part(capacity);
        body.clear();
        for (int idle = 0; idle < 1000; ++idle) {
            const auto got = get.poll(part.data(), part.size());
            if (got.step == Step::data) {
                body.append(reinterpret_cast<const char *>(part.data()), got.bytes);
                idle = 0;
            } else if (got.step != Step::wait) {
                return got.step;
            }
        }
        return Step::wait;
    }
    Step ask(const std::string &answer, std::uint32_t limit = 100) {
        network.answer = answer;
        get.open("/mikrobi/v1/release", {5'000'000, limit});
        return run();
    }
    TestClock clock;
    host::BufferPool pool{1, 2, HttpGet::request_bytes};
    FakeNetwork network{pool, clock};
    HttpGet get;
    std::string body;
};
const std::string ok_head = "HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\n";
} // namespace

TEST_CASE("one request with the identity of the robot brings one body") {
    for (const std::uint32_t piece : {1U, 7U, 2048U}) {
        CAPTURE(piece);
        Rig rig("synthetic-token", 8443);
        rig.network.piece = piece;
        CHECK(rig.ask(ok_head + "CONTENT-LENGTH: 11\r\n\r\nhello world and more") == Step::end);
        CHECK(rig.body == "hello world");
        CHECK(rig.get.reply().code == 200);
        CHECK(rig.get.reply().length == 11);
        CHECK(rig.get.reply().type == Fetch::Type::json);
        CHECK(rig.network.sent ==
              "GET /mikrobi/v1/release HTTP/1.1\r\nHost: robot.test:8443\r\nConnection: close\r\n"
              "Accept-Encoding: identity\r\nAuthorization: Bearer synthetic-token\r\n\r\n");
        CHECK_FALSE(rig.get.closed());
        rig.get.close();
        rig.run();
        CHECK(rig.get.closed());
    }
}

TEST_CASE("an answer that this client cannot take fails") {
    const std::string sized = "Content-Length: 2\r\n";
    const std::string bad[] = {"HTTP/1.0 200 OK\r\n" + sized + "\r\nab",
                               "HTTP/1.1 2x0 OK\r\n" + sized + "\r\nab",
                               "nonsense\r\n\r\n",
                               ok_head + "\r\nab", // No length.
                               ok_head + sized + sized + "\r\nab",
                               ok_head + "Content-Length: -2\r\n\r\nab",
                               ok_head + "Content-Length: 99999999999\r\n\r\nab",
                               ok_head + "Content-Length: 101\r\n\r\nab", // Over the limit.
                               ok_head + sized + "Transfer-Encoding: chunked\r\n\r\nab",
                               ok_head + sized + "Content-Encoding: gzip\r\n\r\nab",
                               ok_head + sized + "no colon\r\n\r\nab",
                               ok_head + sized + "X: " + std::string(3000, 'x') + "\r\n\r\nab"};
    for (const auto &answer : bad) {
        CAPTURE(answer);
        Rig rig;
        CHECK(rig.ask(answer) == Step::failed);
        CHECK(rig.body.empty());
        rig.get.poll(nullptr, 0);
        CHECK(rig.get.closed());
    }
}

TEST_CASE("other answers come with their number") {
    Rig rig;
    CHECK(rig.ask("HTTP/1.1 204 No Content\r\n\r\n") == Step::end);
    CHECK(rig.get.reply().code == 204);
    CHECK(rig.ask("HTTP/1.1 302 Found\r\nLocation: https://other.test/\r\nContent-Length: "
                  "0\r\n\r\n") == Step::end);
    CHECK(rig.get.reply().code == 302);
    CHECK(rig.network.connects == 2); // Nobody follows it.
    CHECK(rig.ask("HTTP/1.1 503 Busy\r\nRetry-After: 120\r\nContent-Length: 0\r\n\r\n") ==
          Step::end);
    CHECK(rig.get.reply().retry_s == 120);
    CHECK(rig.ask("HTTP/1.1 429 Slow\r\nRetry-After: tomorrow\r\nContent-Length: 0\r\n\r\n") ==
          Step::end);
    CHECK(rig.get.reply().retry_s == 0);
}

TEST_CASE("a connection that fails, stalls or ends early fails the request") {
    Rig rig;
    rig.network.refuse = Status::verification_failed;
    CHECK(rig.ask("") == Step::failed);
    CHECK(rig.network.sent.empty()); // No token for a server without a valid certificate.
    rig.network.refuse = Status::ok;

    rig.network.hangs_up = true;
    CHECK(rig.ask(ok_head + "Content-Length: 11\r\n\r\nhello") == Step::failed);
    CHECK(rig.body == "hello");
    rig.network.hangs_up = false;

    CHECK(rig.ask(ok_head) == Step::wait);
    rig.clock.us += HttpGet::stall_us;
    CHECK(rig.run() == Step::failed);

    // Not a stall, but too slow as a whole.
    rig.network.answer = ok_head + "Content-Length: 50\r\n\r\n";
    rig.get.open("/slow", {15'000'000, 100});
    auto step = rig.run();
    for (int i = 0; i < 3 && step == Step::wait; ++i) {
        rig.clock.us += 6'000'000;
        rig.network.answer = "x";
        step = rig.run();
    }
    CHECK(step == Step::failed);

    // The next one still works.
    CHECK(rig.ask(ok_head + "Content-Length: 2\r\n\r\nab") == Step::end);
}

TEST_CASE("a new request takes the place of the old one at any moment") {
    for (int polls = 0; polls < 60; ++polls) {
        CAPTURE(polls);
        Rig rig;
        rig.network.answer = ok_head + "Content-Length: 11\r\n\r\nhello world";
        rig.get.open("/first", {5'000'000, 100});
        std::uint8_t part[4];
        for (int i = 0; i < polls; ++i) {
            rig.get.poll(part, sizeof(part));
        }
        CHECK(rig.ask(ok_head + "Content-Length: 6\r\n\r\nsecond") == Step::end);
        CHECK(rig.body == "second");
        CHECK(rig.network.sent.find("/mikrobi/v1/release") != std::string::npos);
    }
}

TEST_CASE("a token or path that could change the request is never sent") {
    for (const char *bearer : {"", "a b", "a\r\nX: y"}) {
        Rig rig(bearer);
        CHECK(rig.ask(ok_head) == Step::failed);
        CHECK(rig.network.connects == 0);
    }
    Rig rig;
    rig.get.open("/a b", {5'000'000, 100});
    CHECK(rig.run() == Step::failed);
    CHECK(rig.network.connects == 0);
}

TEST_CASE("the same request runs over the real TLS port") {
    TestPki pki(38);
    TlsPeer peer(pki);
    const host::HostMonotonicClock clock;
    host::InjectedWallClock wall(clock);
    wall.set({1'780'000'000'000'000}); // 2026, inside the synthetic certificate.
    host::BufferPool pool(1, 2, 4096);
    host::TlsNetwork network(host::TlsTrust::create({pki.authority_der()}),
                             {{"robot.test", "127.0.0.1"}}, pool, clock, wall);
    const auto slot = [&pool](std::uint16_t index) {
        const auto buffer = pool.buffer(index);
        return HttpGet::Slot{buffer, pool.core_data(buffer.handle)};
    };
    HttpGet get(network, clock, endpoint(peer.port()), "synthetic-token", slot(0), slot(1));
    const std::string expected(10'000, 'x');
    for (int round = 0; round < 2; ++round) { // The second needs a new connection.
        CAPTURE(round);
        peer.outgoing = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                        "Content-Length: 10000\r\n\r\n" +
                        expected;
        peer.received.clear();
        get.open("/mikrobi/v1/artifacts/a", {10'000'000, 10'000});
        std::string body;
        std::array<std::uint8_t, 1000> part{};
        auto step = Step::wait;
        while (step == Step::wait || step == Step::data) {
            peer.step();
            const auto got = get.poll(part.data(), part.size());
            step = got.step;
            body.append(reinterpret_cast<const char *>(part.data()), got.bytes);
        }
        CHECK(step == Step::end);
        CHECK(body == expected);
        CHECK(peer.received.find("Bearer synthetic-token") != std::string::npos);
        get.close();
        while (!get.closed()) {
            peer.step();
            get.poll(nullptr, 0);
        }
        for (int i = 0; i < 20 && !peer.lost; ++i) {
            peer.step();
        }
    }
    CHECK(peer.accepted() == 2);
}
