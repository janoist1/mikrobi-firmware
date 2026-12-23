#include <doctest.h>

#include "clocks.hpp"
#include "source.hpp"

using namespace mikrobi::test;
using mikrobi::tls::TimeKeeper;

namespace {

constexpr std::int64_t kBuild = 1'782'864'000'000'000, kDayUs = 86'400'000'000;

struct Time {
    mikrobi::host::SteppedClock clock;
    mikrobi::tls::TrustedClock utc{clock, {kBuild}, {kBuild + kDayUs}};
    Source source;
    TimeKeeper keeper{source, clock, utc};

    void answer(std::int64_t us, std::uint32_t online = 1) {
        source.answers.push_back(us);
        keeper.poll(online);
    }
};

} // namespace

TEST_CASE("time is asked for once per connection until it is known") {
    Time t;
    t.keeper.poll(0);
    CHECK(t.source.asked == 0);
    for (int turn = 0; turn < 3; ++turn) {
        t.keeper.poll(1);
        t.clock.advance(kDayUs); // The source repeats a lost request itself.
    }
    CHECK(t.source.asked == 1);
    CHECK(t.keeper.ready() == 0);
    t.keeper.poll(0);
    t.keeper.poll(2); // Its waits may have grown without a network.
    CHECK(t.source.asked == 2);
    t.answer(kBuild, 2);
    const auto first = t.keeper.ready();
    CHECK(first != 0);
    t.keeper.poll(0);
    CHECK(t.keeper.ready() == 0);
    t.keeper.poll(3);
    CHECK(t.keeper.ready() != 0);
    CHECK(t.keeper.ready() != first);
    t.keeper.poll(4); // The loss between two polls went unseen.
    CHECK(t.keeper.ready() != first + 1);
    CHECK(t.source.asked == 2);
}

TEST_CASE("a refused answer or a failed request is repeated with a bounded wait") {
    for (const bool refused : {true, false}) {
        CAPTURE(refused);
        Time t;
        t.source.works = refused;
        t.keeper.poll(1);
        for (const std::uint64_t seconds : {15U, 30U, 60U, 120U, 240U, 480U, 960U, 960U}) {
            if (refused) {
                t.answer(0);
            }
            const auto asked = t.source.asked;
            t.clock.advance(seconds * 1'000'000 - 1);
            t.keeper.poll(1);
            CHECK(t.source.asked == asked);
            t.clock.advance(1);
            t.keeper.poll(0); // Not without a network. A new one does not shorten the wait.
            CHECK(t.source.asked == asked);
            t.keeper.poll(1);
            CHECK(t.source.asked == asked + 1);
        }
        t.source.works = true;
        t.answer(kBuild);
        CHECK(t.keeper.ready() != 0);
        // A good answer starts the waits again, and a refused one changes no time.
        t.answer(0);
        const auto asked = t.source.asked;
        CHECK(t.keeper.ready() != 0);
        t.clock.advance(TimeKeeper::first_wait_us);
        t.keeper.poll(1);
        CHECK(t.source.asked == asked + 1);
    }
}

TEST_CASE("a corrected clock gives a new number and a usual adjustment does not") {
    Time t;
    t.keeper.poll(1);
    auto now = kBuild + kDayUs / 2;
    t.answer(now);
    auto ready = t.keeper.ready();
    REQUIRE(ready != 0);
    for (const auto step : {TimeKeeper::correction_us, -TimeKeeper::correction_us}) {
        now += step;
        t.answer(now);
        CHECK(t.keeper.ready() == ready);
        now += step + (step > 0 ? 1 : -1);
        t.answer(now);
        CHECK(t.keeper.ready() != ready);
        CHECK(t.keeper.ready() != 0);
        ready = t.keeper.ready();
    }
    t.clock.advance(kDayUs); // Past the window of believable time.
    t.keeper.poll(1);
    CHECK(t.keeper.ready() == 0);
}

TEST_CASE("a refused certificate asks for the time at once, and once") {
    Time t;
    t.keeper.poll(1);
    t.answer(kBuild + kDayUs / 2); // Believable, but wrong. The source would ask again much later.
    const auto wrong = t.keeper.ready();
    REQUIRE(wrong != 0);
    REQUIRE(t.source.asked == 1);
    t.keeper.doubt();
    for (int turn = 0; turn < 3; ++turn) {
        t.keeper.poll(1);
    }
    CHECK(t.source.asked == 2);
    CHECK(t.keeper.ready() == wrong); // The old time counts until there is a better one.
    t.answer(kBuild);
    CHECK(t.keeper.ready() != 0);
    CHECK(t.keeper.ready() != wrong);
    // Doubt does not shorten the wait after a refused answer.
    t.answer(0);
    t.keeper.doubt();
    t.keeper.poll(1);
    CHECK(t.source.asked == 2);
}
