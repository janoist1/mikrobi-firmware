#ifndef MIKROBI_TESTS_FW067_BOARD_ROBOT_HPP
#define MIKROBI_TESTS_FW067_BOARD_ROBOT_HPP

#include <doctest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "FW-011/fakes.hpp"
#include "allocation.hpp"
#include "memory_network.hpp"
#include "mikrobi/diagnostics/journal.hpp"
#include "mikrobi/ports/robot.hpp"

namespace mikrobi::test {

struct ChipClock final : hal::MonotonicClock {
    explicit ChipClock(const Chip &chip) : chip_(chip) {}
    hal::MonotonicTime now() const noexcept override { return {chip_.time}; }
    const Chip &chip_;
};

// The network of the sim, until it hangs: then no operation ever ends.
struct HangingNetwork final : hal::Network {
    explicit HangingNetwork(hal::Network &port) : port_(port) {}
    hal::Status connect(hal::Request request, const hal::TlsEndpoint &endpoint,
                        hal::Receiver<hal::ConnectResult> receiver) noexcept override {
        return port_.connect(request, endpoint, receiver);
    }
    hal::Status send(hal::Request request, hal::Buffer input,
                     hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        return port_.send(request, input, receiver);
    }
    hal::Status receive(hal::Request request, hal::Buffer output,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        return port_.receive(request, output, receiver);
    }
    hal::Status abort(hal::Request request, hal::Generation through,
                      hal::Receiver<hal::Completion> receiver) noexcept override {
        return port_.abort(request, through, receiver);
    }
    void cancel(hal::Generation through) noexcept override { port_.cancel(through); }
    void poll() noexcept override {
        if (!hangs) {
            port_.poll();
        }
    }
    bool hangs = false;

  private:
    hal::Network &port_;
};

// Knows no speech. The test says how sure each model is.
struct ToldEngine final : wake::Engine {
    unsigned models() const noexcept override { return 2; }
    bool hear(const wake::Block &pcm) noexcept override {
        last = pcm;
        ++blocks;
        return blocks % 3 == 0;
    }
    bool infer(unsigned model, float &probability) noexcept override {
        probability = says.at(model);
        return true;
    }
    void reset() noexcept override { ++resets; }

    std::array<float, 2> says{};
    wake::Block last{};
    unsigned blocks = 0, resets = 0;
};

// The parts of the robot on spies of the drivers and in one thread. A call to the audio task is
// carried out at once, unless the test makes that task deaf.
struct BoardRobot final : app::Bells {
    explicit BoardRobot(Plan plan = {}, std::string bearer = "synthetic",
                        std::uint64_t codec_at = 0)
        : server(std::move(plan)) {
        app::Link::Config link; // Its board is the one that the synthetic server knows.
        const std::string name = "robot.test";
        std::copy(name.begin(), name.end(), link.endpoint.host.begin());
        link.endpoint.port = 8443;
        link.bearer = std::move(bearer);
        rig.chip.answers_at = codec_at;
        REQUIRE(audio.start().ok() == (codec_at == 0));
        talk = std::make_unique<ports::Conversation>(
            app::Link::Ports{port, clock, remote, log, slot(0), slot(1), &recorder}, link,
            [engine = std::minstd_rand(7)](std::uint8_t *out, std::size_t size) mutable {
                for (std::size_t i = 0; i < size; ++i) {
                    out[i] = static_cast<std::uint8_t>(engine() >> 8U);
                }
                return true;
            },
            shared);
    }
    ~BoardRobot() override {
        talk->stop();
        until([this] { return talk->link().closed(); });
        CHECK(talk->link().closed());
        audio.stop([this] { rig.i2s.wait(10'000); });
        CHECK(audio.closed());
        CHECK_FALSE(vitals().audio);
    }

    void serve() noexcept {
        if (!deaf) {
            const auto before = allocation_count();
            audio.poll();
            audio_allocations += allocation_count() - before;
        }
    }
    void ring_audio() noexcept override { serve(); }
    void ring_caller() noexcept override {}
    void await_audio(std::uint32_t limit) noexcept override {
        rig.i2s.run_to(clock.now().us + limit);
    }

    wss::Slot slot(std::uint16_t index) {
        const auto buffer = buffers.buffer(index);
        return {buffer, buffers.core_data(buffer.handle)};
    }
    void pass(std::uint32_t us = 1000) {
        const auto blocks = rig.i2s.blocks;
        rig.i2s.run_to(clock.now().us + us);
        if (rig.i2s.blocks != blocks) {
            serve();
        }
        if (const auto hit = stuck ? std::nullopt : phrases.poll()) {
            hits.push_back(*hit);
        }
        talk->poll(way, wifi);
        journal.poll(recorder);
        const auto now = shared.expression.load();
        if (faces.empty() || faces.back() != now) {
            faces.push_back(now);
        }
    }
    template <class Done> bool until(Done done, std::uint64_t ms = 20'000) {
        for (std::uint64_t i = 0; i < ms && !done(); ++i) {
            pass();
        }
        return done();
    }
    void run(std::uint64_t ms) {
        until([] { return false; }, ms);
    }
    // For minutes in which nothing happens: one pass for each block of the microphone.
    void rest(std::uint64_t ms) {
        for (std::uint64_t i = 0; i < ms; i += 10) {
            pass(10'000);
        }
    }
    bool reaches(session::Phase phase) {
        return until([this, phase] { return talk->link().state().phase == phase; });
    }
    bool online() {
        return until([this] { return talk->link().online(); });
    }
    // A tap that went down so long ago and comes up now.
    void press(std::uint32_t held_ms = 0) {
        shared.pressed_ms = static_cast<std::uint32_t>(clock.now().us / 1000) - held_ms;
        ++shared.presses;
    }
    // Until the hit of a wake phrase, and not longer.
    void say(unsigned model = 0) {
        const auto before = hits.size();
        engine.says.at(model) = 1;
        REQUIRE(until([this, before] { return hits.size() != before; }, 1000));
        engine.says = {};
    }
    // Of the latest event with this name, or -1.
    std::int64_t value_of(const std::string &name) const {
        const auto at =
            std::find_if(log.events.rbegin(), log.events.rend(),
                         [&name](const app::Event &event) { return event.name == name; });
        return at == log.events.rend() ? -1 : at->value;
    }
    ports::Vitals vitals() const { return ports::vitals(shared, remote, clock.now()); }
    std::size_t noted(const std::string &name) const {
        return static_cast<std::size_t>(
            std::count_if(log.events.begin(), log.events.end(),
                          [&name](const app::Event &event) { return event.name == name; }));
    }
    // As the sim lists them: the prefix of an upload depends on the time of the pass,
    // and its level on the microphone.
    std::vector<std::string> decisions() const {
        std::vector<std::string> out;
        for (const auto &event : log.events) {
            const std::string name = event.name;
            const auto value =
                name == "listen_open" || name.rfind("speech_", 0) == 0 ? 0 : event.value;
            out.push_back(name + " " + std::to_string(event.turn) + " " +
                          std::to_string(event.stream) + " " + std::to_string(value));
        }
        return out;
    }

    Rig rig;
    ChipClock clock{rig.chip};
    diag::Slots slots{};
    diag::Recorder recorder{&slots};
    diag::Journal journal;
    app::RemoteVoice remote{*this, clock};
    ports::Shared shared;
    wake::Queue::Store ears_store{};
    wake::Queue ears{ears_store};
    ToldEngine engine;
    ports::WakePart phrases{engine, {{{0.9F, 3}, {0.9F, 3}}}, ears, clock, shared};
    std::vector<wake::Hit> hits;
    ports::AudioPart audio{rig.duplex, clock, remote, shared, &recorder, &ears};
    SyntheticServer server;
    host::BufferPool buffers{2, 2, wss::send_capacity};
    MemoryNetwork network{server, buffers, clock};
    HangingNetwork port{network};
    app::EventLog log;
    std::unique_ptr<ports::Conversation> talk;
    std::vector<app::Expression> faces;
    std::uint32_t way = 1;
    bool wifi = false;  // Only of interest without a way.
    bool deaf = false;  // The audio task hangs.
    bool stuck = false; // The wake task hangs.
    std::size_t audio_allocations = 0;
};

} // namespace mikrobi::test

#endif
