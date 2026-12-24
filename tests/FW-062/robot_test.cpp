#include "sim.hpp"

#include "desktop.hpp"
#include "doubles/scripted_ble.hpp"
#include "doubles/scripted_camera.hpp"
#include "eyes_face.hpp"
#include "mikrobi/board/synthetic.hpp"
#include "mikrobi/board/t25s.hpp"
#include "mikrobi/hal/absent.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using session::Phase;

namespace {
constexpr std::uint64_t audio_free_digest = 14695981039346656037ULL; // FNV-1a of nothing.

// The real eyes on the desktop screen, without a window.
struct DeskFace final : app::Face {
    DeskFace(const hal::MonotonicClock &clock, ui::Geometry size)
        : desk(clock,
               {reinterpret_cast<const std::byte *>(pixels.data()), app::EyesFace::pool_id, 2,
                sizeof(ui::StripSlot)},
               {size.width, size.height}),
          eyes(desk.screen, clock, pixels, size, 7) {}
    void show(app::Expression expression, std::string_view caption) noexcept override {
        eyes.show(expression, caption);
    }
    void sound(std::uint8_t loudness) noexcept override { eyes.sound(loudness); }
    void dress(const ui::Style &style) noexcept override { eyes.dress(style); }
    void poll() noexcept override { eyes.poll(); }
    bool close() noexcept override { return eyes.close(); }

    ui::StripPool pixels{};
    desktop::Desktop desk;
    app::EyesFace eyes;
};

template <class Simulation> void check_two_turns(const Simulation &sim) {
    CHECK(sim.robot->outcome() == app::Outcome::completed);
    CHECK(sim.server.violations == std::vector<std::string>{});
    CHECK(sim.server.trace ==
          std::vector<std::string>{"hello up=20 down=20 resume=none fresh",
                                   "listen_open button auto", "upload server packets=25",
                                   "drained played=12000", "wake button", "listen_open wake auto",
                                   "upload server packets=25", "drained played=12000",
                                   "goodbye shutdown", "close 1000", "disconnected"});
    const auto &counts = sim.robot->link().counts();
    CHECK(counts.completed == 2);
    CHECK(counts.uploads == 2);
    CHECK(counts.scripted_wakes == 1);
    CHECK(counts.aborts == 0);
    CHECK(sim.robot->media().played().samples() == 24000);
    CHECK(sim.robot->media().played().digest() != audio_free_digest);
    CHECK(sim.server.upload_peak() > 0.1);
}
} // namespace

TEST_CASE("two turns replay with identical events and samples in virtual time") {
    const auto replay = [] {
        VirtualSim sim(Setup{{}, two_turns});
        REQUIRE(sim.finish());
        check_two_turns(sim);
        const auto &log = sim.log.events;
        std::vector<std::uint64_t> times(log.size());
        std::transform(log.begin(), log.end(), times.begin(),
                       [](const app::Event &event) { return event.at_us; });
        return std::tuple(sim.events(), times, sim.robot->media().played().digest(),
                          sim.sink.frames_seen, sim.server.upload_digest());
    };
    CHECK(replay() == replay());
}

TEST_CASE("two turns complete in real time with the samples of virtual time") {
    const auto virtual_run = [] {
        VirtualSim sim(Setup{{}, two_turns});
        REQUIRE(sim.finish());
        return std::pair(sim.decisions(), sim.robot->media().played().digest());
    }();
    for (const unsigned pause_ms : {0U, 0U, 20U, 20U}) {
        CAPTURE(pause_ms);
        Setup setup{{}, two_turns};
        setup.pause_ms = pause_ms;
        RealSim sim(setup);
        REQUIRE(sim.finish());
        check_two_turns(sim);
        CHECK(sim.decisions() == virtual_run.first);
        CHECK(sim.robot->media().played().digest() == virtual_run.second);
    }
}

TEST_CASE("late wakes change neither the turns nor the samples") {
    const auto run = [](std::uint64_t pause_ms) {
        Setup setup{{}, two_turns};
        setup.pause_ms = pause_ms;
        VirtualSim sim(setup);
        REQUIRE(sim.finish());
        check_two_turns(sim);
        return std::pair(sim.decisions(), sim.robot->media().played().digest());
    };
    const auto punctual = run(0);
    for (std::uint64_t pause_ms = 5; pause_ms <= 20; pause_ms += 5) {
        CAPTURE(pause_ms);
        CHECK(run(pause_ms) == punctual);
    }
}

TEST_CASE("a scripted wake is labeled and carries no detector evidence") {
    VirtualSim sim(Setup{{}, "wait online\nwake tone\nwait playing\nwait idle\n"});
    REQUIRE(sim.finish());
    CHECK(sim.saw("wake_scripted"));
    CHECK(sim.server.trace.at(1) == "wake button");
    CHECK(sim.robot->link().counts().scripted_wakes == 1);
}

TEST_CASE("a greeting plays without a capture") {
    Setup setup{{}, "wait online\ngreet\nwait playing\nwait idle\n"};
    VirtualSim sim(setup);
    REQUIRE(sim.finish());
    CHECK(sim.server.violations.empty());
    CHECK(sim.robot->link().counts().uploads == 0);
    CHECK(sim.robot->media().played().samples() == 12000);
}

TEST_CASE("frame durations mix per direction and end tails are padded exactly") {
    for (const unsigned up : {20U, 40U, 60U}) {
        for (const unsigned down : {20U, 40U, 60U}) {
            CAPTURE(up);
            CAPTURE(down);
            Setup setup{{},
                        "wait online\ntalk tone\nwait listening\nsleep 331\nfinish\n"
                        "wait playing\nwait idle\n"};
            setup.plan.up_ms = up;
            setup.plan.down_ms = down;
            setup.plan.turns[0].endpoint_after = 0;
            setup.plan.turns[0].reply_samples = 10007;
            setup.link.up_ms = {{20, 40, 60}, 3};
            setup.link.down_ms = {{20, 40, 60}, 3};
            VirtualSim sim(setup);
            REQUIRE(sim.finish());
            CHECK(sim.robot->outcome() == app::Outcome::completed);
            CHECK(sim.server.violations == std::vector<std::string>{});
            CHECK(sim.robot->media().played().samples() == 10007);
            CHECK(sim.saw("listen_stop"));
        }
    }
}

TEST_CASE("the advice to listen opens the next capture behind the acoustic tail") {
    Setup setup;
    setup.plan.turns[0].next = "listen";
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    const auto drained = sim.clock.now().us;
    REQUIRE(sim.reaches(Phase::capture));
    CHECK(sim.clock.now().us - drained >= 200'000);
    CHECK(sim.clock.now().us - drained < 400'000);
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 2; }));
    CHECK(sim.server.trace.at(4) == "listen_open resume auto");
    CHECK(sim.server.violations.empty());
}

TEST_CASE("a filler and the answer drain one after the other") {
    Setup setup{{}, "wait online\ntalk tone\nwait playing\nwait idle\n"};
    setup.plan.turns[0].filler = true;
    setup.plan.turns[0].reply_samples = 60'000; // Longer than the stall limit of the device.
    VirtualSim sim(setup);
    REQUIRE(sim.finish());
    CHECK(sim.server.violations.empty());
    CHECK(sim.robot->media().played().samples() == 4800 + 60'000);
}

TEST_CASE("cancel mutes a reply at once and settles before the next turn") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.run(300);
    sim.robot->link().cancel();
    const auto rendered = sim.sink.frames_seen;
    CHECK(sim.robot->link().state().phase == Phase::waiting);
    REQUIRE(sim.reaches(Phase::idle));
    sim.run(200);
    CHECK(sim.sink.frames_seen == rendered);
    CHECK(sim.server.settled() == 1);
    CHECK(sim.robot->link().counts().settled_cancels == 1);
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    CHECK(sim.server.violations == std::vector<std::string>{});
    CHECK(sim.robot->link().counts().aborts == 0);
}

TEST_CASE("a press or a wake during the settlement of a cancel starts the next turn") {
    for (const bool wake : {false, true}) {
        CAPTURE(wake);
        Setup setup;
        setup.plan.turns[0].reply_samples = 240'000;
        setup.plan.turns.push_back({});
        VirtualSim sim(setup);
        REQUIRE(sim.online());
        sim.robot->link().talk();
        REQUIRE(sim.reaches(Phase::playing));
        sim.robot->link().cancel();
        REQUIRE(sim.robot->link().state().phase == Phase::waiting);
        if (wake) {
            CHECK(sim.robot->link().wake(session::Detector::button, false));
        } else {
            sim.robot->link().talk();
        }
        CHECK(sim.robot->link().state().phase == Phase::waiting);
        REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
        CHECK(sim.robot->link().state().turn == 2);
        CHECK(sim.server.violations == std::vector<std::string>{});
    }
}

TEST_CASE("a press during the settlement of a cancel can be taken back") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.robot->link().cancel();
    sim.robot->link().talk();
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::idle));
    sim.run(500);
    CHECK(sim.robot->link().state().phase == Phase::idle);
    CHECK(sim.robot->link().state().turn == 1);
}

// The owner pressed during a tale, and the robot went to sleep instead of listening (alpha.7).
TEST_CASE("a press during a reply stops it, and the robot listens behind the acoustic tail") {
    for (const auto pressed : {Phase::thinking, Phase::buffering, Phase::playing}) {
        CAPTURE(static_cast<int>(pressed));
        Setup setup;
        setup.plan.turns[0].reply_samples = 240'000;
        setup.plan.turns[0].stalls = pressed == Phase::thinking;
        setup.plan.turns.push_back({});
        VirtualSim sim(setup);
        REQUIRE(sim.online());
        sim.robot->link().talk();
        REQUIRE(sim.reaches(pressed));
        sim.run(pressed == Phase::playing ? 300 : 0);
        const auto stopped = sim.clock.now().us;
        CHECK(sim.robot->link().talk());
        const auto rendered = sim.sink.frames_seen;
        CHECK(sim.robot->link().state().phase == Phase::waiting);
        CHECK(sim.server.settled() == 0);
        REQUIRE(sim.reaches(Phase::capture));
        const auto passed = sim.clock.now().us - stopped;
        CHECK(sim.server.settled() == 1);
        CHECK(sim.sink.frames_seen == rendered);
        CHECK(passed < 400'000);
        const auto &events = sim.log.events;
        const auto open = std::find_if(events.rbegin(), events.rend(), [](const app::Event &event) {
            return std::string(event.name) == "listen_open";
        });
        REQUIRE(open != events.rend());
        if (pressed == Phase::playing) { // Nothing of the reply and its tail is in the prefix.
            REQUIRE(passed >= 200'000);
            CHECK(static_cast<std::uint64_t>(open->value) <= (passed - 200'000) * 16 / 1000);
        }
        REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
        CHECK(std::count(sim.server.trace.begin(), sim.server.trace.end(),
                         "listen_open button auto") == 2);
        CHECK(sim.robot->link().state().turn == 2);
        CHECK(sim.robot->link().counts().sessions == 1);
        CHECK(sim.server.violations == std::vector<std::string>{});
        sim.run(500);
        CHECK(sim.robot->link().state().phase == Phase::idle); // Only one capture for one press.
    }
}

TEST_CASE("the mouth of the sim hears the voice only while it sounds") {
    VirtualSim sim(Setup{});
    REQUIRE(sim.online());
    CHECK(sim.robot->media().loudness() == 0);
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    int loudest = 0;
    sim.until([&] {
        loudest = std::max<int>(loudest, sim.robot->media().loudness());
        return sim.robot->link().state().phase == Phase::idle;
    });
    CHECK(loudest > 200);
    CHECK(sim.robot->media().loudness() == 0);
}

TEST_CASE("the second press during a reply ends the conversation before the capture opens") {
    for (const auto second : {Phase::waiting, Phase::queued}) {
        CAPTURE(static_cast<int>(second));
        Setup setup;
        setup.plan.turns[0].reply_samples = 240'000;
        VirtualSim sim(setup);
        REQUIRE(sim.online());
        sim.robot->link().talk();
        REQUIRE(sim.reaches(Phase::playing));
        CHECK(sim.robot->link().talk());
        REQUIRE(sim.reaches(second));
        CHECK(sim.robot->link().talk());
        REQUIRE(sim.reaches(Phase::idle));
        sim.run(1000);
        CHECK(sim.robot->link().state().phase == Phase::idle);
        CHECK(sim.robot->link().state().turn == 1);
        CHECK(sim.robot->link().counts().cancels == 1);
        CHECK(sim.server.violations == std::vector<std::string>{});
    }
}

TEST_CASE("a press during a reply opens nothing if the cancel is never answered") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    setup.plan.turns[0].settles = false;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return !sim.robot->link().online(); }));
    REQUIRE(sim.online());
    sim.run(1000);
    CHECK(sim.robot->link().state().phase == Phase::idle);
    CHECK(sim.robot->link().counts().uploads == 1);
}

TEST_CASE("a wake during a turn has no effect") {
    VirtualSim sim(Setup{});
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::playing));
    CHECK_FALSE(sim.robot->link().wake(session::Detector::button, false));
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    sim.run(500);
    CHECK(sim.robot->link().counts().scripted_wakes == 0);
}

TEST_CASE("cancel while listening withdraws the upload") {
    Setup setup;
    setup.plan.turns[0].endpoint_after = 0;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::capture));
    sim.run(200);
    sim.robot->link().cancel();
    REQUIRE(sim.reaches(Phase::idle));
    CHECK(sim.server.violations.empty());
    CHECK(sim.robot->link().online());
}

TEST_CASE("crossing cancels settle on both sides") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    setup.plan.turns[0].cancel_after = 20;
    setup.plan.turns.push_back({});
    // Try every phase of the exchange around the moment at which the server decides.
    for (int offset = -6; offset <= 6; ++offset) {
        CAPTURE(offset);
        VirtualSim sim(setup);
        REQUIRE(sim.online());
        sim.robot->link().talk();
        REQUIRE(sim.until([&] { return sim.robot->link().counts().packets_down == 19; }));
        sim.run(static_cast<std::uint64_t>(20 + offset));
        sim.robot->link().cancel();
        REQUIRE(sim.reaches(Phase::idle));
        sim.run(50);
        sim.robot->link().talk();
        REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
        CHECK(sim.server.violations == std::vector<std::string>{});
        CHECK(sim.robot->link().counts().aborts == 0);
    }
}

TEST_CASE("a cancel by the server mutes and is answered") {
    Setup setup;
    setup.plan.turns[0].reply_samples = 240'000;
    setup.plan.turns[0].cancel_after = 20;
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().peer_cancels == 1; }));
    sim.run(50);
    CHECK(sim.server.trace.back() == "cancelled stream=2");
    CHECK(sim.server.violations.empty());
    CHECK(sim.robot->link().state().phase == Phase::idle);
    CHECK(sim.robot->link().online());
}

TEST_CASE("a cancel by the server withdraws uploads that still wait for the writer") {
    // The writer recovers after the cancel or in the same pass that delivers it.
    for (const std::uint64_t stuck_ms : {5U, 0U}) {
        CAPTURE(stuck_ms);
        Setup setup;
        setup.plan.turns[0].endpoint_after = 0;
        setup.plan.turns.push_back({});
        VirtualSim sim(setup);
        REQUIRE(sim.online());
        sim.robot->link().talk();
        REQUIRE(sim.reaches(Phase::capture));
        sim.run(100);
        // Part of a frame is on the wire. The robot finishes that frame and drops the rest.
        sim.network.chunk = 10;
        REQUIRE(sim.until([&] { return sim.network.unsent != 0; }));
        sim.network.blocked = true;
        sim.network.chunk = 1U << 20U;
        sim.run(70);
        sim.server.cancel_turn();
        sim.run(stuck_ms);
        sim.network.blocked = false;
        sim.run(100);
        CHECK(sim.robot->link().counts().peer_cancels == 1);
        CHECK(sim.server.trace.back() == "cancelled stream=0");
        CHECK(sim.server.late_packets == 1);
        CHECK(sim.robot->link().counts().aborts == 0);
        sim.robot->link().talk();
        REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
        CHECK(sim.robot->link().counts().sessions == 1);
        CHECK(sim.server.violations == std::vector<std::string>{});
    }
}

// The HAL cannot recall one loan, and the port has not said whether any byte of this one left. The
// client therefore ends the connection, which FEN-7 allows for a blocked transport.
TEST_CASE("a cancel by the server ends a session whose writer is stuck before the first byte") {
    Setup setup;
    setup.plan.turns[0].endpoint_after = 0;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.reaches(Phase::capture));
    sim.run(100);
    sim.network.blocked = true;
    sim.run(70);
    sim.server.cancel_turn();
    sim.run(5);
    CHECK(sim.robot->link().counts().peer_cancels == 1);
    CHECK_FALSE(sim.robot->link().online());
    CHECK(sim.server.trace.back() == "disconnected");
    sim.network.blocked = false;
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    CHECK(sim.robot->link().counts().sessions == 2);
    CHECK(sim.server.violations == std::vector<std::string>{});
}

TEST_CASE("a press during the wait of an advised capture makes it the user's own") {
    Setup setup;
    setup.plan.turns[0].next = "listen";
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    REQUIRE(sim.robot->link().state().phase == Phase::queued);
    sim.robot->link().talk();
    CHECK(sim.robot->link().state().phase == Phase::queued);
    REQUIRE(sim.reaches(Phase::capture));
    sim.run(5);
    CHECK(sim.server.trace.at(4) == "listen_open button auto");
}

TEST_CASE("a wake right after a reply opens behind the acoustic tail") {
    VirtualSim sim(Setup{});
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 1; }));
    const auto drained = sim.clock.now().us;
    REQUIRE(sim.robot->link().wake(session::Detector::button, false));
    REQUIRE(sim.reaches(Phase::capture));
    CHECK(sim.clock.now().us - drained >= 200'000);
    REQUIRE(sim.until([&] { return sim.robot->link().counts().completed == 2; }));
    CHECK(sim.server.violations.empty());
}

TEST_CASE("a media gap cancels the turn and keeps the session") {
    Setup setup;
    setup.plan.turns[0].gap_after = 5;
    setup.plan.turns.push_back({});
    VirtualSim sim(setup);
    REQUIRE(sim.online());
    sim.robot->link().talk();
    REQUIRE(sim.until([&] { return sim.robot->link().counts().settled_cancels == 1; }));
    CHECK(sim.server.trace.back() == "cancel media_gap");
    CHECK(sim.robot->link().counts().sessions == 1);
    CHECK(sim.robot->link().online());
}

namespace {
void check_looks(ui::Geometry size) {
    DeskFace *face = nullptr;
    Setup setup;
    setup.make_face = [&face, size](const hal::MonotonicClock &clock) {
        auto made = std::make_unique<DeskFace>(clock, size);
        face = made.get();
        return made;
    };
    VirtualSim sim(setup);
    std::vector<std::uint32_t> looks;
    const auto look = [&](Phase phase) {
        REQUIRE(sim.reaches(phase));
        sim.run(50); // The limit for a new activity.
        looks.push_back(face->desk.screen.frame().digest());
    };
    sim.run(5);
    look(Phase::idle);
    sim.robot->link().talk();
    look(Phase::capture);
    look(Phase::playing);
    CHECK(looks[0] != looks[1]);
    CHECK(looks[1] != looks[2]);
    const auto &feedback = face->eyes.feedback();
    CHECK(feedback.presented > 5);
    CHECK(feedback.refused == 0);
    CHECK(feedback.late == 0);
    CHECK(feedback.max_activity_age_us <= 50'000);
}

// What a composition does with a capability of its board.
template <bool present, class Real, class Absent>
using PortOf = std::conditional_t<present, Real, Absent>;
template <bool present> using CameraOf = PortOf<present, host::ScriptedCamera, hal::AbsentCamera>;
template <bool present> using BleOf = PortOf<present, host::ScriptedBle, hal::AbsentBle>;

template <class Event> hal::Receiver<Event> counted(unsigned &events) {
    return {&events,
            [](void *count, const Event &) noexcept { ++*static_cast<unsigned *>(count); }};
}
} // namespace

TEST_CASE("the eyes follow a turn on the desktop screen") {
    check_looks({board::t25s::display::width, board::t25s::display::height});
}

TEST_CASE("the robot runs a second board with another display and without camera and BLE") {
    namespace other = board::synthetic;
    static_assert(other::display::width != board::t25s::display::width &&
                  other::display::height != board::t25s::display::height);
    check_looks({other::display::width, other::display::height});

    static_assert(!other::has_camera);
    static_assert(!other::has_ble);
    static_assert(std::is_same_v<CameraOf<board::t25s::has_camera>, host::ScriptedCamera> &&
                  std::is_same_v<BleOf<board::t25s::has_ble>, host::ScriptedBle>);
    CameraOf<other::has_camera> camera;
    BleOf<other::has_ble> ble;
    hal::Camera &camera_port = camera;
    hal::BleCentral &ble_port = ble;
    host::BufferPool pool(1, 1, 64);
    const auto buffer = pool.buffer(0);
    const hal::Request request{{{1}, 1}, {{1'000'000}}};
    unsigned events = 0;
    const auto transfer = counted<hal::BufferCompletion>(events);
    const auto done = counted<hal::Completion>(events);
    for (const auto status :
         {camera_port.capture(request, buffer, counted<hal::CameraFrame>(events)),
          ble_port.scan(request, counted<hal::BleScanResult>(events)),
          ble_port.connect(request, {}, done), ble_port.read(request, {}, buffer, transfer),
          ble_port.write(request, {}, buffer, transfer),
          ble_port.set_notifications(request, {}, true, done),
          ble_port.next_notification(request, {}, buffer, transfer),
          ble_port.disconnect(request, {1}, done)}) {
        CHECK(status == hal::Status::unavailable);
    }
    camera_port.cancel({1});
    ble_port.cancel({1});
    camera_port.poll();
    ble_port.poll();
    CHECK(events == 0);
    CHECK_FALSE(pool.loaned(buffer.handle));
}
