#include <doctest.h>

#include <sys/socket.h>

#include <cerrno>

#include "mikrobi/tls/trusted_clock.hpp"
#include "network_fixture.hpp"
#include "tcp_socket.hpp"
#include "tls_stream.hpp"

using namespace mikrobi::test;
using mikrobi::tls::TrustedClock;

namespace {

constexpr std::int64_t kDayUs = 86'400'000'000;

struct Time {
    mikrobi::host::SteppedClock monotonic;
    TrustedClock utc{monotonic, {kJuly2026}, {kJuly2026 + kDayUs}};

    Status read(std::int64_t &us) const {
        mikrobi::hal::WallTime now{-1};
        const auto status = utc.read(now);
        us = now.unix_us;
        return status;
    }
};

} // namespace

TEST_CASE("time is unknown until a believable answer and then runs on") {
    Time time;
    std::int64_t now = 0;
    time.monotonic.advance(50);
    CHECK(time.read(now) == Status::clock_unknown);
    CHECK(now == -1);
    for (const auto wrong : {std::int64_t{0}, kJuly2026 - 1, kJuly2026 + kDayUs + 1}) {
        CHECK_FALSE(time.utc.set({wrong}));
        CHECK(time.read(now) == Status::clock_unknown);
    }
    CHECK(time.utc.set({kJuly2026}));
    time.monotonic.advance(1'000);
    CHECK(time.read(now) == Status::ok);
    CHECK(now == kJuly2026 + 1'000);
    // A later wrong answer cannot take the time away or move it.
    CHECK_FALSE(time.utc.set({kJuly2026 - 1}));
    CHECK(time.read(now) == Status::ok);
    CHECK(now == kJuly2026 + 1'000);
    CHECK(time.utc.refused() == 4);
    // A later good one corrects it, also backwards.
    CHECK(time.utc.set({kJuly2026 + 10}));
    CHECK(time.read(now) == Status::ok);
    CHECK(now == kJuly2026 + 10);
}

TEST_CASE("the time since boot never passes for a date") {
    mikrobi::host::SteppedClock monotonic;
    monotonic.advance(1'000);
    const TrustedClock utc(monotonic, {0}, {kJuly2026}); // Bounds that would allow it.
    mikrobi::hal::WallTime now{};
    CHECK(utc.read(now) == Status::clock_unknown);
}

TEST_CASE("time past the upper bound is unknown again") {
    Time time;
    std::int64_t now = 0;
    REQUIRE(time.utc.set({kJuly2026 + kDayUs - 1}));
    time.monotonic.advance(1);
    CHECK(time.read(now) == Status::ok);
    time.monotonic.advance(1);
    CHECK(time.read(now) == Status::clock_unknown);
}

TEST_CASE("TLS waits for trusted time and then checks the certificate against it") {
    TestPki pki(55);
    TlsPeer peer(pki);
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool{1, 2, 4'096};
    TrustedClock utc(clock, {kJuly2026}, {kJuly2026 + 2 * kYearUs});
    TlsNetwork net(TlsTrust::create({pki.authority_der()}), {{"robot.test", "127.0.0.1"}}, pool,
                   clock, utc);
    Events<mikrobi::hal::ConnectResult> connects;
    const auto connect = [&](std::uint64_t generation) {
        REQUIRE(net.connect(request(generation, 1), endpoint("robot.test", peer.port()),
                            connects.receiver()) == Status::ok);
        for (int turn = 0; turn < 2'000 && connects.count() < generation; ++turn) {
            net.poll();
            peer.step();
            net.wait(2);
        }
        return connects.status(generation - 1);
    };
    // The answer of the time source is late, or it is from before the build.
    CHECK(connect(1) == Status::clock_unknown);
    CHECK_FALSE(utc.set({kJuly2026 - kYearUs}));
    CHECK(connect(2) == Status::clock_unknown);
    CHECK(peer.accepted() == 0);
    // Believable, but the certificate has expired by then.
    REQUIRE(utc.set({kJuly2026 + kYearUs}));
    CHECK(connect(3) == Status::verification_failed);
    REQUIRE(utc.set({kJuly2026}));
    CHECK(connect(4) == Status::ok);
}

TEST_CASE("every errno of a lost connection counts as closed") {
    for (const int lost : {EPIPE, ECONNRESET, ECONNABORTED, ENOTCONN}) {
        CHECK(mikrobi::host::tcp_disconnected(lost));
    }
    for (const int other : {0, EIO, ENOMEM, EINVAL, EAGAIN}) {
        CHECK_FALSE(mikrobi::host::tcp_disconnected(other));
    }
    // A socket without a connection: ENOTCONN on macOS and in lwIP, EPIPE on Linux.
    TestPki pki(58);
    mikrobi::host::SteppedClock clock;
    const mikrobi::host::InjectedWallClock utc(clock);
    const auto trust = TlsTrust::create({pki.authority_der()});
    const auto stream = mikrobi::host::TlsStream::open(
        *trust, mikrobi::host::UniqueFd(::socket(AF_INET, SOCK_STREAM, 0)), "robot.test", utc);
    REQUIRE(stream);
    CHECK(stream->handshake() == mikrobi::host::TlsProgress::closed);
}
