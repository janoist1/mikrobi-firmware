#ifndef MIKROBI_TESTS_FW062_SIM_HPP
#define MIKROBI_TESTS_FW062_SIM_HPP

#include <doctest.h>

#include <chrono>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "clocks.hpp"
#include "memory_network.hpp"
#include "robot.hpp"

namespace mikrobi::test {

class SilentFace final : public app::Face {
  public:
    void show(app::Expression, std::string_view) noexcept override {}
    void sound(std::uint8_t) noexcept override {}
    void dress(const ui::Style &) noexcept override {}
    void poll() noexcept override {}
    bool close() noexcept override { return true; }
};

inline app::Clip tone(unsigned ms) {
    app::Clip clip(std::size_t{16} * ms);
    for (std::size_t i = 0; i < clip.size(); ++i) {
        clip[i] = static_cast<std::int16_t>((i / 20) % 2 ? 9000 : -9000); // 400 Hz square.
    }
    return clip;
}

inline app::Link::Random seeded(std::uint32_t seed) {
    return [engine = std::minstd_rand(seed)](std::uint8_t *out, std::size_t size) mutable {
        for (std::size_t i = 0; i < size; ++i) {
            out[i] = static_cast<std::uint8_t>(engine() >> 8U);
        }
        return true;
    };
}

using MakeFace = std::function<std::unique_ptr<app::Face>(const hal::MonotonicClock &)>;
struct Setup {
    Plan plan{};
    std::string script{}; // Empty for a test that drives the robot itself.
    app::Link::Config link{};
    std::uint32_t seed = 7;
    std::uint64_t pause_ms = 0; // Now and then the owner wakes this much later.
    MakeFace make_face{};       // Without it nothing is drawn.
};

// One robot against one synthetic server. Virtual time moves a millisecond per pass. In real time
// the same passes follow the host clock.
template <class Clock> struct Sim {
    explicit Sim(Setup setup) : server(setup.plan), pause_ms(setup.pause_ms) {
        const std::string name = "sim.localhost";
        std::copy(name.begin(), name.end(), setup.link.endpoint.host.begin());
        setup.link.endpoint.port = 8443;
        setup.link.bearer = "synthetic";
        const app::Clips clips{{"tone", std::make_shared<const app::Clip>(tone(600))}};
        auto scenario = app::parse_scenario(setup.script, clips);
        REQUIRE(scenario.error_line == 0);
        app::Robot::Config config;
        config.link = setup.link;
        config.steps = std::move(scenario.steps);
        config.seed = setup.seed;
        face = setup.make_face ? setup.make_face(clock) : std::make_unique<SilentFace>();
        robot = std::make_unique<app::Robot>(
            app::Robot::Parts{network, clock, track, sink, log, *face, &track, slot(0), slot(1)},
            std::move(config), seeded(setup.seed));
        robot->start();
    }
    ~Sim() {
        robot->quit();
        for (int i = 0; i < 2000 && live; ++i) {
            pass();
        }
        CHECK_FALSE(live);
    }

    wss::Slot slot(std::uint16_t index) {
        const auto buffer = buffers.buffer(index);
        return {buffer, buffers.core_data(buffer.handle)};
    }
    void pass() {
        live = robot->poll();
        const auto ms = pause_ms && ++passes % 40 == 0 ? pause_ms : 1;
        if constexpr (std::is_same_v<Clock, host::SteppedClock>) {
            clock.advance(ms * 1000);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
    }
    // False if the time ran out first.
    template <class Done> bool until(Done done, std::uint64_t ms = 20'000) {
        const auto end = clock.now().us + ms * 1000;
        while (!done() && clock.now().us < end) {
            pass();
        }
        return done();
    }
    void run(std::uint64_t ms) {
        until([] { return false; }, ms);
    }
    bool finish(std::uint64_t ms = 60'000) {
        return until([this] { return !live; }, ms);
    }
    bool reaches(session::Phase phase) {
        return until([this, phase] { return robot->link().state().phase == phase; });
    }
    bool online() {
        return until([this] { return robot->link().online(); });
    }
    // Ordered names and values, without times.
    std::vector<std::string> events() const {
        std::vector<std::string> out(log.events.size());
        std::transform(log.events.begin(), log.events.end(), out.begin(), [](const auto &event) {
            return std::string(event.name) + " " + std::to_string(event.turn) + " " +
                   std::to_string(event.stream) + " " + std::to_string(event.value);
        });
        return out;
    }
    // What the turn, the wire and the audio did. The expression is sampled once per pass, and the
    // prefix of an upload depends on when that pass came, so a late wake may change both.
    std::vector<std::string> decisions() const {
        std::vector<std::string> out;
        for (const auto &event : log.events) {
            const std::string name = event.name;
            if (name.rfind("eyes_", 0) != 0) {
                const auto value =
                    name == "listen_open" || name.rfind("speech_", 0) == 0 ? 0 : event.value;
                out.push_back(name + " " + std::to_string(event.turn) + " " +
                              std::to_string(event.stream) + " " + std::to_string(value));
            }
        }
        return out;
    }
    // The value of the last event with this name.
    std::int64_t last(const std::string &name) const {
        const auto found = std::find_if(log.events.rbegin(), log.events.rend(),
                                        [&name](const auto &event) { return name == event.name; });
        return found == log.events.rend() ? -1 : found->value;
    }
    bool saw(const std::string &name) const {
        return std::any_of(log.events.begin(), log.events.end(),
                           [&name](const app::Event &event) { return name == event.name; });
    }

    Clock clock;
    SyntheticServer server;
    host::BufferPool buffers{2, 2, wss::send_capacity};
    MemoryNetwork network{server, buffers, clock};
    app::Track track;
    audio::NumericSink sink{24000};
    app::EventLog log;
    std::unique_ptr<app::Face> face;
    std::unique_ptr<app::Robot> robot;
    bool live = true;
    const std::uint64_t pause_ms;
    unsigned passes = 0;
};
using VirtualSim = Sim<host::SteppedClock>;
using RealSim = Sim<host::HostMonotonicClock>;

inline const char *const two_turns = "wait online\n"
                                     "talk tone\n"
                                     "wait playing\n"
                                     "wait idle\n"
                                     "sleep 100 50\n"
                                     "wake tone\n"
                                     "wait playing\n"
                                     "wait idle\n";

} // namespace mikrobi::test

#endif
