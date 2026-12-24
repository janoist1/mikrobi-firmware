#include <doctest.h>

#include "mikrobi/cues/explicit.hpp"

using namespace mikrobi;
using cues::Cue;
using cues::Explicit;
using cues::Facts;
using cues::Notice;
using cues::Way;

namespace {
// The phases of a turn as the owner sees them.
struct Session {
    Explicit cues;
    Facts facts;
    std::uint64_t now = 1'000'000;

    explicit Session(bool quiet = false) : cues(quiet) { facts.asked = true; }
    cues::Signal pass() {
        now += 2000;
        const auto signal = cues.step(facts, now);
        facts.attempt = false;
        return signal;
    }
    void listen(bool asked) {
        facts.asked = asked;
        facts.opening = true;
        facts.working = facts.thinking = false;
        CHECK_FALSE(pass().cue);
    }
    cues::Signal think(bool spoken = true) {
        facts.opening = false;
        facts.working = facts.thinking = true;
        facts.questions += spoken ? 1U : 0U;
        return pass();
    }
    cues::Signal end(std::uint32_t &count, bool listens = false) {
        facts.working = facts.thinking = false;
        facts.opening = listens;
        facts.asked = facts.asked && !listens;
        ++count;
        return pass();
    }
};
} // namespace

TEST_CASE("each reason to be offline answers every attempt at once and in its own words") {
    for (const auto way :
         {Way::no_setup, Way::no_wifi, Way::no_internet, Way::no_server, Way::refused}) {
        CAPTURE(static_cast<int>(way));
        Session robot;
        robot.facts.way = way;
        CHECK(robot.pass().notice == Notice::none); // Nobody asked.
        for (int i = 0; i < 2; ++i) {
            robot.facts.attempt = true;
            const auto signal = robot.pass();
            CHECK(signal.cue == Cue::sorry);
            CHECK(static_cast<int>(signal.notice) == static_cast<int>(way));
            CHECK_FALSE(robot.pass().cue);
        }
        robot.now += Explicit::shown_us - 10'000;
        CHECK(robot.pass().notice != Notice::none);
        robot.now += 10'000;
        CHECK(robot.pass().notice == Notice::none);
    }
}

TEST_CASE("the words about the network go as soon as the server is back") {
    Session robot;
    robot.facts.way = Way::no_wifi;
    robot.facts.attempt = true;
    robot.pass();
    robot.facts.way = Way::open;
    const auto signal = robot.pass();
    CHECK(signal.notice == Notice::none);
    CHECK_FALSE(signal.cue);
}

TEST_CASE("the end of a question sounds once, and only if somebody spoke") {
    Session robot;
    robot.listen(true);
    CHECK(robot.think().cue == Cue::heard);
    ++robot.facts.questions; // Both sides closed the upload.
    CHECK_FALSE(robot.pass().cue);

    Session silent;
    silent.listen(false);
    CHECK_FALSE(silent.think(false).cue);
    const auto end = silent.end(silent.facts.empty);
    CHECK_FALSE(end.cue);
    CHECK(end.notice == Notice::none); // The conversation is just over.
}

TEST_CASE("an answer that has begun already gets no cue in front of it") {
    Session robot;
    robot.listen(true);
    robot.facts.opening = false;
    robot.facts.working = true; // Buffering, in the same pass as the end of the question.
    ++robot.facts.questions;
    CHECK_FALSE(robot.pass().cue);
}

TEST_CASE("a question without a word gets a friendly answer") {
    for (const bool spoken : {false, true}) {
        CAPTURE(spoken);
        Session robot;
        robot.listen(true);
        robot.think(spoken);
        const auto signal = robot.end(robot.facts.empty);
        CHECK(signal.cue == Cue::unclear);
        CHECK(signal.notice == Notice::unclear);
        CHECK_FALSE(cues::error(signal.notice));
    }
}

TEST_CASE("nothing sounds when the microphone opens again, but the words stay") {
    Session robot;
    robot.listen(true);
    robot.think();
    auto signal = robot.end(robot.facts.empty, true);
    CHECK_FALSE(signal.cue);
    CHECK(signal.notice == Notice::unclear);
    signal = robot.pass();
    CHECK(signal.notice == Notice::unclear);
    CHECK(robot.think().notice == Notice::none); // The next question is under way.
    signal = robot.end(robot.facts.failed, true);
    CHECK_FALSE(signal.cue);
}

TEST_CASE("a failed turn says so, unless the server has excused itself") {
    Session robot;
    robot.listen(true);
    robot.think();
    auto signal = robot.end(robot.facts.failed);
    CHECK(signal.cue == Cue::sorry);
    CHECK(signal.notice == Notice::failed);

    robot.listen(true);
    robot.think();
    ++robot.facts.replies;
    signal = robot.end(robot.facts.failed);
    CHECK_FALSE(signal.cue);
    CHECK(signal.notice == Notice::failed);
}

TEST_CASE("a turn that breaks tells the reason") {
    Session robot;
    robot.listen(true);
    robot.think();
    robot.facts.way = Way::no_server;
    auto signal = robot.end(robot.facts.broken);
    CHECK(signal.cue == Cue::sorry);
    CHECK(signal.notice == Notice::no_server);
    robot.facts.way = Way::open;
    robot.listen(true);
    robot.think();
    signal = robot.end(robot.facts.broken);
    CHECK(signal.cue == Cue::sorry);
    CHECK(signal.notice == Notice::failed);
}

TEST_CASE("a quiet robot still shows everything") {
    Session robot(true);
    robot.listen(true);
    CHECK_FALSE(robot.think().cue);
    auto signal = robot.end(robot.facts.empty);
    CHECK_FALSE(signal.cue);
    CHECK(signal.notice == Notice::unclear);
    robot.facts.way = Way::no_wifi;
    robot.facts.attempt = true;
    signal = robot.pass();
    CHECK_FALSE(signal.cue);
    CHECK(signal.notice == Notice::no_wifi);
}
