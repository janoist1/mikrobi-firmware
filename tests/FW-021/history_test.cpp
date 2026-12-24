#include "mikrobi/audio/history.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <type_traits>

#include <doctest.h>

#include "allocation.hpp"
#include "mikrobi/dsp/front_end.hpp"

using namespace mikrobi::audio;
using mikrobi::hal::Status;

namespace {

SpeechBlock tick(std::uint64_t first) {
    SpeechBlock block{};
    std::generate(block.begin(), block.end(),
                  [&first] { return static_cast<std::int16_t>(first++ % 30001); });
    return block;
}

void feed(History &history, std::uint64_t first, std::uint64_t end) {
    for (; first < end; first += 160) {
        REQUIRE(history.push({first}, tick(first), false) == Status::ok);
    }
}

void consume(History &history, std::uint64_t id, std::uint64_t first, std::uint64_t end) {
    SpeechBlock out{};
    while (first < end) {
        out.fill(-1);
        const auto read = history.read({id}, out);
        REQUIRE(read.status == CaptureStatus::ok);
        REQUIRE(read.first.value == first);
        const auto count = std::min<std::uint64_t>(out.size(), end - first);
        REQUIRE(read.count == count);
        auto expected = tick(first);
        std::fill_n(expected.data() + count, expected.size() - count, -1);
        REQUIRE(out == expected);
        first += count;
    }
    const auto previous = out;
    CHECK(history.read({id}, out).status == CaptureStatus::wait);
    CHECK(out == previous);
}

} // namespace

TEST_CASE("cold wake keeps exactly five hundred milliseconds") {
    History history({0});
    feed(history, 0, 24000);
    CHECK(sizeof(History::Ring) == 80000);
    CHECK(history.wake({1}, {15999}).status == CaptureStatus::retry_capture);
    CHECK(history.wake({1}, {16000}).status == CaptureStatus::stale);
    const auto open = history.wake({2}, {16000});
    REQUIRE(open.status == CaptureStatus::ok);
    CHECK(open.first.value == 16000);
    CHECK(open.pre_samples == 8000);
    consume(history, 2, 16000, 24000);
}

TEST_CASE("one cursor crosses wrap and the live boundary once") {
    History history({0});
    feed(history, 0, 8160);
    const auto open = history.wake({4}, {7903});
    REQUIRE(open.status == CaptureStatus::ok);
    CHECK(open.pre_samples == 257);
    CHECK(history.wake({4}, {7903}).status == CaptureStatus::stale);
    CHECK(history.wake({5}, {8160}).status == CaptureStatus::busy);
    CHECK(history.playback({5}) == Status::busy);
    feed(history, 8160, 8320);
    consume(history, 4, 7903, 8320);
    for (unsigned first = 8320; first < 32000; first += 160) {
        feed(history, first, first + 160);
        consume(history, 4, first, first + 160);
    }
}

TEST_CASE("resume preserves the first clean consonant and clipped speech") {
    using namespace mikrobi::dsp;
    EnergyVad vad;
    FrontEnd dsp(vad, {Source::native16, Mode::speech, 512});
    History history({213});
    feed(history, 0, 160);
    REQUIRE(history.playback({1}) == Status::ok);
    feed(history, 160, 480);
    CHECK(history.resume({1}).status == CaptureStatus::wait);
    CHECK(history.wake({2}, {320}).status == CaptureStatus::busy);
    REQUIRE(history.drain({1}, {350}) == Status::ok);
    CHECK(history.resume({1}).status == CaptureStatus::wait);
    Block16 input{};
    input[82] = 900;
    input[83] = 20000;
    input[84] = -20000;
    input[85] = 3;
    Frame frame;
    REQUIRE(dsp.process({480}, input, frame) == Status::ok);
    REQUIRE(history.push(frame.first, frame.speech, frame.discontinuity) == Status::ok);
    const auto open = history.resume({1});
    REQUIRE(open.status == CaptureStatus::ok);
    CHECK(open.first.value == 563);
    CHECK(open.pre_samples == 77);
    SpeechBlock output{};
    const auto read = history.read({1}, output);
    REQUIRE(read.status == CaptureStatus::ok);
    CHECK(read.first.value == 563);
    CHECK(read.count == 77);
    CHECK(output[0] == 32767);
    CHECK(output[1] == -32768);
    CHECK(output[2] == 6);
    CHECK(std::all_of(output.begin() + 3, output.end(), [](auto s) { return s == 0; }));
}

TEST_CASE("drain at equality permits immediate silent resume") {
    History history({0});
    REQUIRE(history.playback({1}) == Status::ok);
    feed(history, 0, 320);
    REQUIRE(history.drain({1}, {320}) == Status::ok);
    const auto open = history.resume({1});
    REQUIRE(open.status == CaptureStatus::ok);
    CHECK(open.first.value == 320);
    CHECK(open.pre_samples == 0);
    CHECK(history.resume({1}).status == CaptureStatus::stale);
    consume(history, 1, 320, 320);
    feed(history, 320, 480);
    consume(history, 1, 320, 480);
}

TEST_CASE("every tail phase returns the exact clean suffix on the next tick") {
    for (unsigned phase = 0; phase < 160; ++phase) {
        CAPTURE(phase);
        History history({37});
        REQUIRE(history.playback({1}) == Status::ok);
        feed(history, 0, 160);
        REQUIRE(history.drain({1}, {123 + phase}) == Status::ok);
        feed(history, 160, 320);
        const auto open = history.resume({1});
        REQUIRE(open.status == CaptureStatus::ok);
        CHECK(open.first.value == 160 + phase);
        CHECK(open.pre_samples == 160 - phase);
        consume(history, 1, 160 + phase, 320);
    }
}

TEST_CASE("successive playback marks cannot shorten a pending tail") {
    History history({51});
    REQUIRE(history.playback({2}) == Status::ok);
    REQUIRE(history.drain({2}, {290}) == Status::ok);
    CHECK(history.playback({2}) == Status::stale);
    REQUIRE(history.playback({3}) == Status::ok);
    CHECK(history.resume({2}).status == CaptureStatus::stale);
    REQUIRE(history.drain({3}, {270}) == Status::ok);
    feed(history, 160, 320);
    CHECK(history.resume({3}).status == CaptureStatus::wait);
    feed(history, 320, 480);
    REQUIRE(history.resume({3}).status == CaptureStatus::ok);
    consume(history, 3, 341, 480);
}

TEST_CASE("late drain reveals only the retained clean suffix") {
    History history({17});
    REQUIRE(history.playback({1}) == Status::ok);
    feed(history, 0, 8320);
    REQUIRE(history.drain({1}, {302}) == Status::ok);
    CHECK(history.resume({1}).status == CaptureStatus::retry_capture);
    CHECK(history.resume({1}).status == CaptureStatus::stale);
    REQUIRE(history.playback({2}) == Status::ok);
    feed(history, 8320, 8800);
    CHECK(history.drain({1}, {8400}) == Status::stale);
    CHECK(history.drain({2}, {8319}) == Status::invalid);
    REQUIRE(history.drain({2}, {8400}) == Status::ok);
    CHECK(history.drain({2}, {8320}) == Status::stale);
    REQUIRE(history.resume({2}).status == CaptureStatus::ok);
    consume(history, 2, 8417, 8800);
}

TEST_CASE("wake cannot reach across playback or a tail") {
    History history({300});
    feed(history, 0, 160);
    REQUIRE(history.playback({1}) == Status::ok);
    feed(history, 160, 320);
    REQUIRE(history.drain({1}, {302}) == Status::ok);
    feed(history, 320, 800);
    CHECK(history.wake({2}, {0}).status == CaptureStatus::retry_capture);
    CHECK(history.wake({3}, {601}).status == CaptureStatus::retry_capture);
    REQUIRE(history.wake({4}, {602}).status == CaptureStatus::ok);
    consume(history, 4, 602, 800);
}

TEST_CASE("discontinuities retire unread and caught up cursors") {
    History history({0});
    feed(history, 0, 320);
    REQUIRE(history.wake({1}, {17}).status == CaptureStatus::ok);
    feed(history, 480, 640);
    SpeechBlock out{};
    out.fill(-1);
    CHECK(history.read({1}, out).status == CaptureStatus::retry_capture);
    CHECK(out[0] == -1);
    history.fence({1});
    feed(history, 640, 800);
    REQUIRE(history.wake({2}, {640}).status == CaptureStatus::ok);
    consume(history, 2, 640, 800);
    REQUIRE(history.push({800}, tick(800), true) == Status::ok);
    CHECK(history.read({2}, out).status == CaptureStatus::retry_capture);
}

TEST_CASE("a fresh wake cannot splice an old span after a gap") {
    History history({0});
    feed(history, 0, 160);
    feed(history, 320, 480);
    CHECK(history.wake({1}, {159}).status == CaptureStatus::retry_capture);
    REQUIRE(history.push({480}, tick(480), true) == Status::ok);
    CHECK(history.wake({2}, {479}).status == CaptureStatus::retry_capture);
    REQUIRE(history.wake({3}, {480}).status == CaptureStatus::ok);
    consume(history, 3, 480, 640);
}

TEST_CASE("a full ring never silently replaces unread samples") {
    History history({0});
    feed(history, 0, 8000);
    REQUIRE(history.wake({1}, {159}).status == CaptureStatus::ok);
    feed(history, 8000, 40000);
    SpeechBlock out{};
    REQUIRE(history.read({1}, out).status == CaptureStatus::ok);
    feed(history, 40000, 40480);
    out.fill(-1);
    CHECK(history.read({1}, out).status == CaptureStatus::retry_capture);
    CHECK(history.read({1}, out).status == CaptureStatus::retry_capture);
    CHECK(out[0] == -1);
    history.fence({1});
    feed(history, 40480, 48480);
    REQUIRE(history.wake({2}, {40480}).status == CaptureStatus::ok);
    REQUIRE(history.read({2}, out).count == 160);
    feed(history, 48480, 48640);
    consume(history, 2, 40640, 48640);
}

// The first trial of the wake phrases on the robot lost every question here (alpha.5).
TEST_CASE("a writer little faster than speech catches up with a wake prefix") {
    History history({0});
    feed(history, 0, 8000);
    REQUIRE(history.wake({1}, {1440}).status == CaptureStatus::ok);
    SpeechBlock out{};
    std::uint64_t next = 8000;
    std::uint64_t read = 1440;
    while (read < next) { // Six blocks out for five blocks in.
        feed(history, next, next + 800);
        next += 800;
        for (int i = 0; i < 6 && read < next; ++i) {
            const auto part = history.read({1}, out);
            REQUIRE(part.status == CaptureStatus::ok);
            REQUIRE(part.first.value == read);
            read += part.count;
        }
    }
    CHECK(history.read({1}, out).status == CaptureStatus::wait);
}

TEST_CASE("live backlog has a separate two second limit") {
    History history({0});
    feed(history, 0, 320);
    REQUIRE(history.wake({1}, {0}).status == CaptureStatus::ok);
    feed(history, 320, 32320);
    consume(history, 1, 0, 32320);
    feed(history, 32320, 64480);
    SpeechBlock out{};
    CHECK(history.read({1}, out).status == CaptureStatus::retry_capture);
}

TEST_CASE("crossed fences preserve drain and isolate replacement windows") {
    History history({45});
    REQUIRE(history.playback({3}) == Status::ok);
    history.fence({3});
    CHECK(history.playback({4}) == Status::busy);
    CHECK(history.wake({4}, {0}).status == CaptureStatus::busy);
    REQUIRE(history.drain({3}, {15}) == Status::ok);
    feed(history, 0, 160);
    CHECK(history.resume({3}).status == CaptureStatus::stale);
    CHECK(history.wake({4}, {59}).status == CaptureStatus::retry_capture);
    REQUIRE(history.wake({5}, {60}).status == CaptureStatus::ok);
    history.fence({5});
    feed(history, 160, 320);
    history.fence({5});
    CHECK(history.wake({6}, {159}).status == CaptureStatus::retry_capture);
    REQUIRE(history.wake({7}, {160}).status == CaptureStatus::ok);
    history.fence({5});
    SpeechBlock out{};
    CHECK(history.read({5}, out).status == CaptureStatus::stale);
    consume(history, 7, 160, 320);
    history.fence({9});
    CHECK(history.read({7}, out).status == CaptureStatus::stale);
    CHECK(history.wake({9}, {320}).status == CaptureStatus::stale);
}

TEST_CASE("invalid clocks cannot poison history or clear a playback barrier") {
    History history({2});
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    constexpr auto last = max - max % 160;
    CHECK(history.playback({0}) == Status::invalid);
    CHECK(history.wake({0}, {0}).status == CaptureStatus::invalid);
    CHECK(history.wake({1}, {1}).status == CaptureStatus::invalid);
    REQUIRE(history.playback({1}) == Status::ok);
    CHECK(history.drain({1}, {max - 1}) == Status::invalid);
    CHECK(history.resume({1}).status == CaptureStatus::wait);
    REQUIRE(history.drain({1}, {158}) == Status::ok);
    feed(history, 0, 320);
    CHECK(history.push({160}, {}, true) == Status::stale);
    CHECK(history.push({321}, {}, true) == Status::invalid);
    CHECK(history.push({last}, {}, true) == Status::invalid);
    REQUIRE(history.resume({1}).status == CaptureStatus::ok);
    consume(history, 1, 160, 320);
    history.fence({1});
    REQUIRE(history.push({last - 160}, tick(last - 160), false) == Status::ok);
    REQUIRE(history.wake({2}, {last - 160}).status == CaptureStatus::ok);
    consume(history, 2, last - 160, last);
}

TEST_CASE("independent windows allocate nothing and keep their own clocks") {
    static_assert(!std::is_copy_constructible_v<History>);
    using mikrobi::test::allocation_count;
    SpeechBlock a{};
    SpeechBlock b{};
    const auto before = allocation_count();
    History first({16});
    History second({0});
    const auto playing = first.playback({1});
    const auto drain = first.drain({1}, {0});
    const auto pushed = first.push({0}, tick(0), false);
    const auto other = second.push({0}, tick(1000), false);
    const auto resume = first.resume({1});
    const auto wake = second.wake({1}, {0});
    const auto one = first.read({1}, a);
    first.fence({1});
    const auto two = second.read({1}, b);
    const auto after = allocation_count();
    CHECK(after == before);
    CHECK(playing == Status::ok);
    CHECK(drain == Status::ok);
    CHECK(pushed == Status::ok);
    CHECK(other == Status::ok);
    CHECK(resume.status == CaptureStatus::ok);
    CHECK(wake.status == CaptureStatus::ok);
    CHECK(one.count == 144);
    CHECK(two.count == 160);
    CHECK(a[0] == 16);
    CHECK(b == tick(1000));
}
