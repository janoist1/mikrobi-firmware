#ifndef MIKROBI_TESTS_FW061_NETWORK_FIXTURE_HPP
#define MIKROBI_TESTS_FW061_NETWORK_FIXTURE_HPP

#include <doctest.h>

#include <algorithm>
#include <functional>
#include <string>

#include "clocks.hpp"
#include "support.hpp"
#include "tls_network.hpp"
#include "tls_peer.hpp"

namespace mikrobi::test {

using hal::Status;
using host::TlsNetwork;
using host::TlsTrust;

constexpr std::int64_t kJuly2026 = 1'782'864'000'000'000;
constexpr std::int64_t kYearUs = 31'536'000'000'000;

inline hal::TlsEndpoint endpoint(const std::string &host, std::uint16_t port) {
    hal::TlsEndpoint result{};
    std::copy(host.begin(), host.end(), result.host.begin());
    result.port = port;
    return result;
}

// Counts the readings, so a test can tell when certificates were verified.
class CountingWallClock final : public hal::WallClock {
  public:
    explicit CountingWallClock(const hal::MonotonicClock &clock) : source(clock) {}
    Status read(hal::WallTime &output) const noexcept override {
        ++reads;
        if (on_read) {
            on_read();
        }
        return source.read(output);
    }
    host::InjectedWallClock source;
    mutable int reads = 0;
    std::function<void()> on_read; // What happens during a reading.
};

// One robot and one server. Virtual time never moves by itself, so only the test expires work.
struct Link {
    explicit Link(TestPki &server, const TestPki &trusted)
        : peer(server),
          net(TlsTrust::create({trusted.authority_der()}),
              {{"robot.test", "127.0.0.1"}, {"other.test", "127.0.0.1"}}, pool, clock, utc) {
        wall.set({kJuly2026});
    }
    explicit Link(TestPki &pki) : Link(pki, pki) {}

    // Socket readiness paces the loop. The bound only ends a failing test.
    template <typename Done> bool drive(Done done) {
        for (int turn = 0; turn < 2'000 && !done(); ++turn) {
            net.poll();
            peer.step();
            net.wait(2);
        }
        return done();
    }
    Status submit_connect(std::uint64_t generation, const std::string &host = "robot.test",
                          std::uint64_t due_us = kLate) {
        return net.connect(request(generation, 1, due_us), endpoint(host, peer.port()),
                           connects.receiver());
    }
    Status connect(std::uint64_t generation, const std::string &host = "robot.test") {
        const auto before = connects.count();
        REQUIRE(submit_connect(generation, host) == Status::ok);
        REQUIRE(drive([&] { return connects.count() > before; }));
        return connects.status(before);
    }
    void open(std::uint64_t generation) {
        REQUIRE(connect(generation) == Status::ok);
        REQUIRE(drive([&] { return peer.established(); }));
    }
    // Leave send slot 0 stuck behind full socket buffers. Returns the next free sequence.
    std::uint64_t block_sends(std::uint64_t generation) {
        peer.reading = false;
        std::uint64_t sequence = 2;
        for (; sequence < 10'000; ++sequence) {
            const auto before = sends.count();
            REQUIRE(net.send(request(generation, sequence, 100), slot(pool, 0, 4'000),
                             sends.receiver()) == Status::ok);
            net.poll();
            if (sends.count() == before) {
                net.wait(100); // The kernel may still be moving bytes to the peer's buffer.
                net.poll();
            }
            if (sends.count() == before) {
                break;
            }
            REQUIRE(sends.status(before) == Status::ok);
            accepted_bytes += sends.all.back().bytes;
        }
        REQUIRE(pool.loaned(pool.buffer(0).handle));
        sends.all.clear();
        return sequence + 1;
    }
    bool any_loaned() const {
        bool loaned = false;
        for (std::uint16_t index = 0; index < 6; ++index) {
            loaned = loaned || pool.loaned(pool.buffer(index).handle);
        }
        return loaned;
    }

    std::size_t accepted_bytes = 0; // By block_sends, most of it still in kernel buffers.
    TickingClock clock;
    CountingWallClock utc{clock};
    host::InjectedWallClock &wall = utc.source;
    host::BufferPool pool{1, 6, 10'000};
    TlsPeer peer;
    TlsNetwork net;
    Events<hal::ConnectResult> connects;
    Events<hal::BufferCompletion> sends;
    Events<hal::BufferCompletion> receives;
    Events<hal::Completion> aborts;
};

} // namespace mikrobi::test

#endif
