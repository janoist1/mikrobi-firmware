#include "model/release.hpp"
#include "model/resume.hpp"
#include "model/turn.hpp"
#include "subjects.hpp"

using namespace harness;

TEST_CASE("seeded device models agree after every step") {
    for (unsigned seed = 0; seed < 200; ++seed) {
        run_model<Turn>(seed, 200);
        run_model<Resume>(seed, 200);
        run_model<Release>(seed, 200);
    }
}

namespace {
template <class Machine, class Event>
Port play(Machine &machine, std::initializer_list<Event> script) {
    Port port;
    for (const auto event : script) {
        REQUIRE(machine.step(event, port).invariant());
    }
    return port;
}

template <class Machine, class Subject> void reject(Subject mutant) {
    for (unsigned seed = 0; seed < 200; ++seed) {
        auto trial = mutant;
        const auto prefix = first_failure<Machine>(seed, 200, trial);
        if (prefix != 0) {
            CAPTURE(seed);
            CAPTURE(prefix);
            auto earlier = mutant;
            CHECK(first_failure<Machine>(seed, prefix - 1, earlier) == 0);
            CHECK(first_failure<Machine>(seed, prefix, mutant) == prefix);
            return;
        }
    }
    FAIL("mutant survived");
}
} // namespace

TEST_CASE("turn fence rejects stale streams and callbacks through settlement") {
    using A = Action;
    Turn turn;
    const auto trace = play<Turn, Input>(turn, {{A::start},
                                                {A::abort},
                                                {A::start},
                                                {A::commit},
                                                {A::callback, 1, 1, 1, 1},
                                                {A::callback, 1, 1, 1, 2},
                                                {A::close_input},
                                                {A::reply},
                                                {A::filler},
                                                {A::end_media},
                                                {A::drain},
                                                {A::answer},
                                                {A::callback, 1, 1, 2},
                                                {A::callback, 1, 1, 4},
                                                {A::abort},
                                                {A::peer_cancel},
                                                {A::peer_cancel},
                                                {A::start},
                                                {A::callback, 1, 1, 4},
                                                {A::pump},
                                                {A::ack},
                                                {A::start},
                                                {A::commit}});
    CHECK(trace.attempts() == std::vector<Attempt>{{Effect::open, 1, 1},
                                                   {Effect::upload, 1, 1},
                                                   {Effect::play, 1, 4},
                                                   {Effect::fence, 1},
                                                   {Effect::cancel, 1},
                                                   {Effect::cancelled, 1, 4},
                                                   {Effect::open, 2, 3}});
    CHECK(turn.state.phase == Phase::capture);
}

TEST_CASE("crossed opener retires its stream and missing ack closes") {
    using A = Action;
    Turn turn;
    play<Turn, Input>(turn, {{A::start},
                             {A::commit},
                             {A::close_input},
                             {A::abort},
                             {A::reply},
                             {A::answer},
                             {A::callback, 1, 1, 2}});
    CHECK(turn.state.playback == 2);
    const auto trace = play<Turn, Input>(turn, {{A::timeout}, {A::ack}, {A::start}, {A::commit}});
    CHECK(trace.attempts() == std::vector<Attempt>{{Effect::close}});
    CHECK(turn.state.phase == Phase::closed);
}

TEST_CASE("reconnect offers only settled context and never replays") {
    using L = Link;
    Resume resume;
    const auto trace = play(resume, {L::connect, L::accept, L::open, L::finish, L::open, L::cancel,
                                     L::loss, L::connect, L::lose_ack, L::boundary, L::connect,
                                     L::accept, L::open, L::callback});
    CHECK(trace.attempts() == std::vector<Attempt>{{Effect::hello},
                                                   {Effect::open, 1, 1},
                                                   {Effect::open, 2, 3},
                                                   {Effect::fence, 2},
                                                   {Effect::cancel, 2},
                                                   {Effect::hello, 1, 1},
                                                   {Effect::hello, 1, 1},
                                                   {Effect::open, 1, 1}});
    CHECK(resume.state.sid == 3);
    CHECK(resume.state.context == Context::resumed);
    play(resume, {L::loss, L::expire, L::connect, L::accept});
    CHECK(resume.state.context == Context::expired);
    play(resume, {L::loss, L::connect, L::foreign});
    CHECK(resume.state.context == Context::expired);
    play(resume, {L::loss, L::connect, L::fresh});
    CHECK(resume.state.context == Context::fresh);
}

TEST_CASE("attempt limit and withdrawal survive resets") {
    using U = Update;
    Release ota;
    play<Release, Request>(ota, {{U::offer, 2},
                                 {U::download},
                                 {U::bad},
                                 {U::withdraw},
                                 {U::reset},
                                 {U::offer, 1},
                                 {U::download},
                                 {U::offer, 2},
                                 {U::download},
                                 {U::bad},
                                 {U::download},
                                 {U::reset}});
    CHECK(ota.state.attempts == 3);
    CHECK(ota.state.outcome == Outcome::failed);
    CHECK(ota.state.last == 2);
    play<Release, Request>(ota, {{U::offer, 2}, {U::download}});
    CHECK(ota.state.phase == Stage::idle);
}

TEST_CASE("trial death and reset after validity choose opposite slots") {
    using U = Update;
    for (auto decision : {U::previous, U::reset, U::timeout, U::healthy, U::mark_valid}) {
        Release ota;
        const auto trace = play<Release, Request>(ota, {{U::offer, 1},
                                                        {U::unsafe},
                                                        {U::download},
                                                        {U::select},
                                                        {U::verified},
                                                        {U::reset},
                                                        {U::busy},
                                                        {U::select},
                                                        {U::withdraw},
                                                        {U::select},
                                                        {U::reset},
                                                        {U::offline},
                                                        {decision},
                                                        {U::reset},
                                                        {U::offer, 1}});
        const bool ok = decision == U::mark_valid || decision == U::healthy;
        CHECK(ota.state.outcome == (ok ? Outcome::confirmed : Outcome::rolled_back));
        CHECK(ota.state.running == (ok ? 1 : 0));
        std::vector<Attempt> expected{{Effect::stage, 1}, {Effect::select, 1}};
        if (ok) {
            expected.push_back({Effect::valid, 1});
        }
        expected.push_back({Effect::persist, 1, static_cast<unsigned>(ota.state.outcome)});
        CHECK(trace.attempts() == expected);
    }
}

TEST_CASE("prefix oracle detects skipped fences stale output and late retries") {
    reject<Turn>(TurnDevice{Fault::skip_fence});
    reject<Turn>(TurnDevice{Fault::stale_stream});
    reject<Turn>(TurnDevice{Fault::late_write});
    reject<Turn>(TurnDevice{Fault::duplicate_ack});
}

TEST_CASE("prefix oracle detects replay and unsafe release decisions") {
    reject<Resume>(ResumeDevice{Fault::replay});
    reject<Release>(ReleaseDevice{Fault::keep_trial});
    reject<Release>(ReleaseDevice{Fault::retry_selection});
    reject<Release>(ReleaseDevice{Fault::refund});
}

TEST_CASE("release preserves zero and incompatible selection high water") {
    using U = Update;
    Release ota;
    play<Release, Request>(ota, {{U::offer, 0}});
    CHECK(ota.state.phase == Stage::offered);
    play<Release, Request>(ota, {{U::withdraw}, {U::incompatible, 9}, {U::reset}, {U::offer, 8}});
    CHECK(ota.state.high == 9);
    CHECK(ota.state.last == -1);
    CHECK(ota.state.phase == Stage::idle);
    play<Release, Request>(ota, {{U::installed, 10}, {U::offer, 9}});
    CHECK(ota.state.last == 10);
    CHECK(ota.state.outcome == Outcome::confirmed);
    play<Release, Request>(ota, {{U::offer, 11},
                                 {U::download},
                                 {U::verified},
                                 {U::select},
                                 {U::reset},
                                 {U::mark_valid, 0, 30001}});
    CHECK(ota.state.outcome == Outcome::rolled_back);
    CHECK(ota.state.phase == Stage::idle);
}

TEST_CASE("blocked cancellation and unsolicited acknowledgement end the socket") {
    for (auto action : {Action::blocked_abort, Action::ack}) {
        Turn turn;
        const auto trace = play<Turn, Input>(turn, {{Action::start}, {Action::commit}, {action}});
        CHECK(trace.attempts() ==
              std::vector<Attempt>{{Effect::open, 1, 1}, {Effect::fence, 1}, {Effect::close}});
        CHECK(turn.state.phase == Phase::closed);
    }
}

TEST_CASE("reconnect adapter drives a separate turn owner") {
    using L = Link;
    ComposedDevice device;
    play(device, {L::connect, L::accept, L::open, L::loss, L::connect, L::accept, L::open});
    CHECK(device.owner.view.sid == 2);
    CHECK(device.owner.view.token == 2);
    for (unsigned seed = 0; seed < 200; ++seed) {
        run_model<Resume, ComposedDevice>(seed, 200);
    }
}

TEST_CASE("new session restarts wire ids but never reuses a capture token") {
    using A = Action;
    Turn turn;
    play<Turn, Input>(turn, {{A::start}, {A::commit}, {A::blocked_abort}, {A::reconnect}});
    const auto trace = play<Turn, Input>(turn, {{A::start},
                                                {A::commit},
                                                {A::callback, 1, 1, 1, 2},
                                                {A::callback, 2, 1, 1, 1},
                                                {A::callback, 2, 1, 1, 2}});
    CHECK(trace.attempts() == std::vector<Attempt>{{Effect::open, 1, 1}, {Effect::upload, 1, 1}});
    CHECK(turn.state.sid == 2);
}
