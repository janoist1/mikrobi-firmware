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
        run_model<Turn, LedgerTurn>(seed, 200);
        run_model<Release, Slots>(seed, 200);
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
    CAPTURE(static_cast<unsigned>(mutant.fault));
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
                                                {A::reply, 1, 1},
                                                {A::filler, 1, 1, 2},
                                                {A::end_media, 1, 1, 2},
                                                {A::drain},
                                                {A::answer, 1, 1, 4},
                                                {A::callback, 1, 1, 2},
                                                {A::callback, 1, 1, 4},
                                                {A::abort},
                                                {A::peer_cancel, 1, 1},
                                                {A::peer_cancel, 1, 1},
                                                {A::start},
                                                {A::callback, 1, 1, 4},
                                                {A::pump},
                                                {A::ack, 1, 1},
                                                {A::start},
                                                {A::commit}});
    CHECK(trace.attempts() == std::vector<Attempt>{{Effect::open, 1, 1},
                                                   {Effect::upload, 1, 1},
                                                   {Effect::listen_close, 1, 1},
                                                   {Effect::playout, 1, 2},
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
                             {A::reply, 1, 1},
                             {A::answer, 1, 1, 2},
                             {A::callback, 1, 1, 2}});
    CHECK(turn.state.playback == 2);
    const auto trace =
        play<Turn, Input>(turn, {{A::timeout}, {A::ack, 1, 1}, {A::start}, {A::commit}});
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
                                 {U::finish, 0, 0, CheckResult::bad},
                                 {U::withdraw},
                                 {U::reset},
                                 {U::offer, 1},
                                 {U::download},
                                 {U::offer, 2},
                                 {U::download},
                                 {U::finish, 0, 0, CheckResult::bad},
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
    for (auto decision : {U::boot_previous, U::reset, U::timeout, U::healthy, U::mark_valid}) {
        Release ota;
        const auto trace = play<Release, Request>(ota, {{U::offer, 1},
                                                        {U::unsafe},
                                                        {U::download},
                                                        {U::select},
                                                        {U::finish},
                                                        {U::reset},
                                                        {U::busy},
                                                        {U::select},
                                                        {U::withdraw},
                                                        {U::select},
                                                        {U::reset},
                                                        {U::server_down},
                                                        {decision},
                                                        {U::reset},
                                                        {U::offer, 1}});
        const bool ok = decision == U::mark_valid || decision == U::healthy;
        CHECK(ota.state.outcome == (ok ? Outcome::confirmed : Outcome::rolled_back));
        CHECK(ota.state.running == (ok ? 1 : 0));
        std::vector<Attempt> expected{
            {Effect::stage, 1}, {Effect::persist, 1, selected_mark}, {Effect::select, 1}};
        if (ok) {
            expected.push_back({Effect::valid, 1});
        }
        expected.push_back({Effect::persist, 1, static_cast<unsigned>(ota.state.outcome)});
        CHECK(trace.attempts() == expected);
    }
}

TEST_CASE("prefix oracle detects skipped fences stale output and late retries") {
    reject<Turn>(TurnDevice{Fault::crossed_role});
    reject<Turn>(TurnDevice{Fault::crossed_twice});
    reject<Turn>(TurnDevice{Fault::unchecked_cancel});
    reject<Turn>(TurnDevice{Fault::keep_queue});
    reject<Turn>(TurnDevice{Fault::upload_after_queued_close});
    reject<Turn>(TurnDevice{Fault::upload_closed});
    reject<Turn>(TurnDevice{Fault::old_token});
    reject<Turn>(TurnDevice{Fault::ignore_ids});
    reject<Turn>(TurnDevice{Fault::skip_fence});
    reject<Turn>(TurnDevice{Fault::stale_stream});
    reject<Turn>(TurnDevice{Fault::late_write});
    reject<Turn>(TurnDevice{Fault::duplicate_ack});
}

TEST_CASE("prefix oracle detects replay and unsafe release decisions") {
    reject<Resume>(ResumeDevice{Fault::ignore_ack});
    reject<Resume>(ResumeDevice{Fault::late_deadline});
    reject<Release>(ReleaseDevice{Fault::select_first});
    reject<Release>(ReleaseDevice{Fault::free_timeout});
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
    play<Release, Request>(
        ota,
        {{U::withdraw}, {U::offer, 9, 0, CheckResult::incompatible}, {U::reset}, {U::offer, 8}});
    CHECK(ota.state.high == 9);
    CHECK(ota.state.last == -1);
    CHECK(ota.state.phase == Stage::idle);
    play<Release, Request>(ota, {{U::offer, 10, 0, CheckResult::installed}, {U::offer, 9}});
    CHECK(ota.state.last == 10);
    CHECK(ota.state.outcome == Outcome::confirmed);
    play<Release, Request>(ota, {{U::offer, 11},
                                 {U::download},
                                 {U::finish},
                                 {U::select},
                                 {U::reset},
                                 {U::mark_valid, 0, 30001}});
    CHECK(ota.state.outcome == Outcome::rolled_back);
    CHECK(ota.state.phase == Stage::idle);
}

TEST_CASE("blocked cancellation and unsolicited acknowledgement end the socket") {
    for (auto action : {Action::blocked_abort, Action::ack}) {
        Turn turn;
        const auto trace =
            play<Turn, Input>(turn, {{Action::start}, {Action::commit}, {action, 1, 1}});
        CHECK(trace.attempts() ==
              std::vector<Attempt>{{Effect::open, 1, 1},
                                   {Effect::fence, 1},
                                   {Effect::close, action == Action::ack ? 1002U : 0U}});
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

TEST_CASE("invalid order fences and closes an active turn") {
    using A = Action;
    for (auto action : {A::reply, A::filler, A::answer, A::finish}) {
        Turn turn;
        auto trace = play<Turn, Input>(
            turn, {{A::start},
                   {A::commit},
                   {action, 1, 1, action == A::answer || action == A::filler ? 2U : 0U}});
        CHECK(turn.state.phase == Phase::closed);
        CHECK(trace.attempts() == std::vector<Attempt>{{Effect::open, 1, 1},
                                                       {Effect::fence, 1},
                                                       {Effect::close, 1002}});
    }
}

TEST_CASE("retired peer controls cannot settle a new turn") {
    using A = Action;
    Turn turn;
    play<Turn, Input>(turn, {{A::start},
                             {A::commit},
                             {A::close_input},
                             {A::finish, 1, 1},
                             {A::start},
                             {A::commit},
                             {A::close_input},
                             {A::finish, 1, 1}});
    CHECK(turn.state.phase == Phase::thinking);
    Turn wrong = turn;
    const auto rejected = play<Turn, Input>(wrong, {{A::peer_close, 1, 2, 1}});
    CHECK(rejected.attempts() == std::vector<Attempt>{{Effect::fence, 2}, {Effect::close, 1002}});
    auto reopened = play<Turn, Input>(wrong, {{A::reconnect}, {A::greeting}, {A::finish, 1, 1}});
    CHECK(reopened.attempts() ==
          std::vector<Attempt>{{Effect::greeting, 1}, {Effect::fence, 1}, {Effect::close, 1002}});
    CHECK(wrong.state.phase == Phase::closed);
    play<Turn, Input>(turn, {{A::reply, 1, 2}, {A::answer, 1, 2, 4}});
    CHECK(turn.state.phase == Phase::closed);
}

TEST_CASE("active ack is fatal and cancel has a one second deadline") {
    using L = Link;
    Resume resume;
    const auto trace = play(resume, {L::connect, L::accept, L::open, L::ack});
    CHECK(resume.state.phase == Connection::closed);
    CHECK(trace.attempts() ==
          std::vector<Attempt>{
              {Effect::hello}, {Effect::open, 1, 1}, {Effect::fence, 1}, {Effect::close, 1002}});
    for (auto time : {L::boundary, L::expire}) {
        Resume timed;
        play(timed, {L::connect, L::accept, L::open, L::cancel, time});
        CHECK(timed.state.phase == Connection::closed);
        CHECK(timed.state.settled == 0);
    }
}

TEST_CASE("download timeout consumes an attempt and selection persists first") {
    using U = Update;
    Release ota;
    play<Release, Request>(ota, {{U::offer, 1}, {U::download}, {U::mark_valid, 0, 30001}});
    CHECK(ota.state.phase == Stage::downloading);
    play<Release, Request>(ota, {{U::timeout}});
    CHECK(ota.state.attempts == 1);
    CHECK(ota.state.phase == Stage::offered);
    const auto trace = play<Release, Request>(ota, {{U::download}, {U::finish}, {U::select}});
    CHECK(trace.attempts() == std::vector<Attempt>{{Effect::stage, 1},
                                                   {Effect::persist, 1, selected_mark},
                                                   {Effect::select, 1}});
}

TEST_CASE("reserved capture greeting and notice allocate independent ids") {
    using A = Action;
    Turn turn;
    const auto trace = play<Turn, Input>(turn, {{A::greeting},
                                                {A::reply, 1, 1, 0, 0, Kind::greeting},
                                                {A::answer, 1, 1, 2, 0, Kind::greeting},
                                                {A::end_media, 1, 1, 2},
                                                {A::drain},
                                                {A::finish, 1, 1},
                                                {A::notify},
                                                {A::finish, 1, 2},
                                                {A::reserve},
                                                {A::commit},
                                                {A::close_input},
                                                {A::close_input},
                                                {A::callback, 1, 3, 1, 1},
                                                {A::reply, 1, 3},
                                                {A::answer, 1, 3, 4},
                                                {A::end_media, 1, 3, 4},
                                                {A::callback, 1, 3, 1, 1},
                                                {A::drain},
                                                {A::drain},
                                                {A::abort},
                                                {A::drain}});
    CHECK(trace.attempts() == std::vector<Attempt>{{Effect::greeting, 1},
                                                   {Effect::playout, 1, 2},
                                                   {Effect::notify, 2},
                                                   {Effect::reserve, 3},
                                                   {Effect::open, 3, 1},
                                                   {Effect::listen_close, 3, 1},
                                                   {Effect::playout, 3, 4},
                                                   {Effect::fence, 3},
                                                   {Effect::cancel, 3}});
}

TEST_CASE("correctly tagged late upload and withdrawn token stay silent") {
    using A = Action;
    TurnDevice device;
    auto trace = play<TurnDevice, Input>(device, {{A::start},
                                                  {A::abort},
                                                  {A::start},
                                                  {A::commit},
                                                  {A::callback, 1, 1, 1, 1},
                                                  {A::peer_close, 1, 1, 1},
                                                  {A::callback, 1, 1, 1, 2},
                                                  {A::reply, 1, 1},
                                                  {A::callback, 1, 1, 1, 2},
                                                  {A::answer, 1, 1, 2},
                                                  {A::callback, 1, 1, 1, 2}});
    CHECK(trace.attempts() == std::vector<Attempt>{{Effect::open, 1, 1}});
    CHECK(device.view.phase == Phase::playing);
}

TEST_CASE("cancel deadline charges only excess time to resume") {
    using L = Link;
    Resume resume;
    play(resume, {L::connect, L::accept, L::open, L::cancel, L::almost});
    CHECK(resume.state.phase == Connection::cancelling);
    CHECK(play(resume, {L::tick}).attempts() == std::vector<Attempt>{{Effect::close}});
    play(resume, {L::boundary, L::connect, L::accept});
    CHECK(resume.state.context == Context::resumed);
}

TEST_CASE("reset between selected record and slot request cannot retry") {
    using U = Update;
    Release ota;
    auto trace = play<Release, Request>(ota, {{U::offer, 9},
                                              {U::download},
                                              {U::finish},
                                              {U::select, 0, 0, CheckResult::good, true},
                                              {U::reset},
                                              {U::offer, 9},
                                              {U::select}});
    CHECK(ota.state.outcome == Outcome::rolled_back);
    CHECK(trace.attempts() ==
          std::vector<Attempt>{{Effect::stage, 1},
                               {Effect::persist, 9, selected_mark},
                               {Effect::persist, 9, static_cast<unsigned>(Outcome::rolled_back)}});
}

TEST_CASE("failure identifies event states and complete traces") {
    TurnDevice mutant{Fault::duplicate_ack};
    std::ostringstream report;
    REQUIRE(first_failure<Turn>(0, 200, mutant, &report) > 0);
    const auto text = report.str();
    CHECK(text.find("trace=[") != text.rfind("trace=["));
    CHECK(text.find("cancelled(") != text.rfind("cancelled("));
    for (const auto *label : {"seed=0", "step=", "event=peer_cancel",
                              "expected state=", "actual state=", "trace=[", "cancelled("}) {
        CHECK(text.find(label) != std::string::npos);
    }
}

TEST_CASE("server settlement closes the crossing window and repeated cancel is inert") {
    using A = Action;
    for (auto last : {A::finish, A::ack, A::peer_cancel}) {
        Turn t;
        play<Turn, Input>(
            t, {{A::greeting}, {A::reply, 1, 1, 0, 0, Kind::greeting}, {A::abort}, {last, 1, 1}});
        if (last != A::peer_cancel) {
            Turn ended = t;
            CHECK(play<Turn, Input>(ended, {{A::peer_cancel, 1, 1}}).attempts() ==
                  std::vector<Attempt>{{Effect::close, 1002}});
        }
        CHECK(play<Turn, Input>(t, {{A::answer, 1, 1, 2, 0, Kind::greeting}}).attempts() ==
              std::vector<Attempt>{{Effect::close, 1002}});
    }
    Turn t;
    play<Turn, Input>(t, {{A::greeting}, {A::peer_cancel, 1, 1}});
    CHECK(play<Turn, Input>(t, {{A::peer_cancel, 1, 1, 8}}).attempts().empty());
    CHECK(t.result == Turn::Result::discard);
}

TEST_CASE("live controls reject foreign streams late endpoint and duplicate media end") {
    using A = Action;
    Turn reply;
    play<Turn, Input>(reply, {{A::start}, {A::commit}, {A::close_input}, {A::reply, 1, 1}});
    for (auto invalid : {Input{A::peer_cancel, 1, 1, 2}, Input{A::peer_close, 1, 1, 1},
                         Input{A::end_media, 1, 1, 2}}) {
        auto t = reply;
        if (invalid.action == A::end_media) {
            play<Turn, Input>(t, {{A::answer, 1, 1, 2}, {A::end_media, 1, 1, 2}});
        }
        CHECK(play<Turn, Input>(t, {invalid}).attempts() ==
              std::vector<Attempt>{{Effect::fence, 1}, {Effect::close, 1002}});
    }
}

TEST_CASE("cancel cannot name playback from an earlier turn") {
    using A = Action;
    const auto cancel = [](auto device) {
        play<decltype(device), Input>(device, {{A::greeting},
                                               {A::reply, 1, 1, 0, 0, Kind::greeting},
                                               {A::answer, 1, 1, 2, 0, Kind::greeting},
                                               {A::end_media, 1, 1, 2},
                                               {A::drain},
                                               {A::finish, 1, 1},
                                               {A::greeting}});
        return play<decltype(device), Input>(device, {{A::peer_cancel, 1, 2, 2}});
    };
    const std::vector<Attempt> rejected{{Effect::fence, 2}, {Effect::close, 1002}};
    CHECK(cancel(Turn{}).attempts() == rejected);
    CHECK(cancel(TurnDevice{}).attempts() == rejected);
    CHECK(cancel(LedgerTurn{}).attempts() == rejected);
    CHECK(cancel(TurnDevice{Fault::older_playback}).attempts() != rejected);
}

TEST_CASE("finish before a turn is a future control") {
    Resume r;
    CHECK(play(r, {Link::connect, Link::accept, Link::finish}).attempts() ==
          std::vector<Attempt>{{Effect::hello}, {Effect::close, 1002}});
    CHECK(r.state.phase == Connection::closed);
}

TEST_CASE("unmarked pending boot generates resets instead of candidate confirmation") {
    Release ota;
    play<Release, Request>(ota, {{Update::offer, 1},
                                 {Update::download},
                                 {Update::finish},
                                 {Update::select},
                                 {Update::reset}});
    REQUIRE(ota.state.phase == Stage::pending_boot);
    Draws random{std::mt19937(1)};
    for (unsigned i = 0; i < 200; ++i) {
        REQUIRE(ota.generate(random).action != Update::boot_candidate);
    }
}

TEST_CASE("queued close stops capture before the socket accepts it") {
    using A = Action;
    const auto probe = [](auto device) {
        const auto trace = play<decltype(device), Input>(device, {{A::start},
                                                                  {A::commit},
                                                                  {A::block},
                                                                  {A::callback, 1, 1, 1, 1},
                                                                  {A::close_input},
                                                                  {A::callback, 1, 1, 1, 1},
                                                                  {A::close_input},
                                                                  {A::unblock}});
        CHECK(trace.attempts() == std::vector<Attempt>{{Effect::open, 1, 1},
                                                       {Effect::upload, 1, 1},
                                                       {Effect::listen_close, 1, 1}});
    };
    probe(Turn{});
    probe(TurnDevice{});
    probe(LedgerTurn{});
}
