#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <random>

#include "clocks.hpp"
#include "console.hpp"
#include "options.hpp"
#include "robot.hpp"
#include "tls_network.hpp"

// Standard output carries JSON lines only: `ready` once the first session is negotiated, `event`
// lines on request and one `report` at the end. app::output_text names them all.

namespace {
using namespace mikrobi;
using app::Outcome;

enum Exit : int {
    success = 0,
    usage = 2,
    setup = 3,
    denied = 4,
    timed_out = 5,
    stuck = 6, // A port did not close. Never expected, but better than a hang.
};

std::atomic<bool> interrupted{false};
extern "C" void interrupt(int) { interrupted.store(true); }

int fail(int code, const std::string &why) {
    std::fprintf(stderr, "mikrobi_sim: %s\n", why.c_str());
    return code;
}

class Printer final : public app::Observer {
  public:
    explicit Printer(bool enabled) : enabled_(enabled) {}
    void note(const app::Event &event) override {
        if (enabled_) {
            std::printf("{\"type\":\"event\",\"at_us\":%" PRIu64
                        ",\"name\":\"%s\",\"turn\":%" PRIu32 ",\"stream\":%" PRIu32
                        ",\"value\":%" PRId64 "}\n",
                        event.at_us, event.name, event.turn, event.stream, event.value);
            std::fflush(stdout);
        }
    }

  private:
    const bool enabled_;
};

class NoFace final : public app::Face {
  public:
    void show(app::Expression, std::string_view) noexcept override {}
    void sound(std::uint8_t) noexcept override {}
    void dress(const ui::Style &) noexcept override {}
    void poll() noexcept override {}
    bool close() noexcept override { return true; }
};

app::Link::Random random_source(const std::optional<std::uint32_t> &seed) {
    if (seed) {
        return [engine = std::minstd_rand(*seed)](std::uint8_t *out, std::size_t size) mutable {
            for (std::size_t i = 0; i < size; ++i) {
                out[i] = static_cast<std::uint8_t>(engine() >> 8U);
            }
            return true;
        };
    }
    return [](std::uint8_t *out, std::size_t size) {
        std::random_device entropy;
        std::generate_n(out, size, [&entropy] { return static_cast<std::uint8_t>(entropy()); });
        return true;
    };
}

struct Field {
    const char *name;
    std::uint64_t value;
};

void report(const app::Robot &robot, std::uint64_t elapsed_us, int code) {
    const auto &link = robot.link().counts();
    const auto &wire = robot.link().transport();
    const auto &media = robot.media();
    const Field fields[] = {
        {"exit_code", static_cast<std::uint64_t>(code)},
        {"elapsed_us", elapsed_us},
        {"steps_done", robot.steps_done()},
        {"steps_ignored", robot.steps_ignored()},
        {"sessions", link.sessions},
        {"resumed", link.resumed},
        {"disconnects", link.disconnects},
        {"uploads", link.uploads},
        {"packets_up", link.packets_up},
        {"packets_down", link.packets_down},
        {"transcripts", link.transcripts},
        {"turns_completed", link.completed},
        {"turns_empty", link.empty},
        {"turns_busy", link.busy},
        {"turns_expired", link.expired},
        {"turns_failed", link.failed},
        {"turns_broken", link.broken},
        {"replies_sounded", link.sounded},
        {"cancels", link.cancels},
        {"cancels_settled", link.settled_cancels},
        {"peer_cancels", link.peer_cancels},
        {"recoverable_errors", link.recoverable},
        {"scripted_wakes", link.scripted_wakes},
        {"detector_wakes", link.detector_wakes}, // The sim links no detector, so it stays 0.
        {"speech_lost", link.speech_lost},
        {"withdrawn_opens", link.withdrawn_opens},
        {"transport_aborts", link.aborts},
        {"last_close_code", link.last_close},
        {"writer_overflows", wire.overflow},
        {"capture_gaps", media.gaps()},
        {"underruns", media.underruns()},
        {"played_samples", media.played().samples()},
        {"volume", robot.volume()},
        {"speech_gain", robot.hearing().applied(tools::Knob::speech_gain)},
        {"hold", robot.hearing().applied(tools::Knob::hold)},
    };
    std::printf("{\"type\":\"report\"");
    for (const auto &field : fields) {
        std::printf(",\"%s\":%" PRIu64, field.name, field.value);
    }
    // As text, because many JSON readers round numbers above 2^53.
    std::printf(",\"played_digest\":\"%016" PRIx64 "\"}\n", media.played().digest());
    std::fflush(stdout);
}

int exit_code(Outcome outcome) {
    switch (outcome) {
    case Outcome::denied:
        return denied;
    case Outcome::timed_out:
        return timed_out;
    default:
        return success;
    }
}

// Poll at least once per audio tick, at once when something is due, and on socket activity.
bool drive(app::Robot &robot, app::Console *console, const hal::MonotonicClock &clock,
           const host::TlsNetwork &network) {
    constexpr std::uint64_t patience_us = 5'000'000;
    std::uint64_t ending_us = 0;
    bool ready = false;
    while (robot.poll()) {
        const auto now = clock.now().us;
        if (console) {
            console->step(robot);
        }
        if (!ready && robot.link().online()) {
            ready = true;
            std::printf("{\"type\":\"ready\",\"elapsed_us\":%" PRIu64 "}\n", now);
            std::fflush(stdout);
        }
        if (interrupted.load()) {
            robot.quit();
        }
        if (robot.outcome() != Outcome::running) {
            ending_us = ending_us ? ending_us : now;
            if (now - ending_us > patience_us) {
                return false;
            }
        }
        const auto due = robot.next_due();
        const auto wait_ms = due > now ? (due - now + 999) / 1000 : 0;
        const std::uint64_t most = console ? 1 : 10; // Device audio wants a finer cadence.
        network.wait(static_cast<int>(std::min(wait_ms, most)));
    }
    while (console && !console->close()) {
        if (clock.now().us - ending_us > 2 * patience_us) {
            return false;
        }
    }
    return true;
}

hal::TlsEndpoint endpoint(const app::Options &options) {
    hal::TlsEndpoint result{};
    std::copy(options.host.begin(), options.host.end(), result.host.begin());
    result.port = options.port;
    return result;
}

int run(const app::Options &options, app::Inputs inputs) {
    const host::HostMonotonicClock clock;
    host::InjectedWallClock wall(clock);
    wall.set(host::host_utc());

    auto trust = host::TlsTrust::create(inputs.anchors);
    if (!trust) {
        return fail(setup, "CA file holds no usable certificate");
    }
    const auto console = options.interactive() ? app::make_console(clock) : nullptr;
    if (options.interactive() && !(console && console->open(options))) {
        return fail(setup, "this build or machine has no such interactive device");
    }

    host::BufferPool buffers(2, 2, wss::send_capacity);
    host::TlsNetwork network(std::move(trust), {{options.host, app::server_address(options)}},
                             buffers, clock, wall);
    const auto slot = [&buffers](std::uint16_t index) {
        const auto buffer = buffers.buffer(index);
        return wss::Slot{buffer, buffers.core_data(buffer.handle)};
    };
    app::Track track;
    audio::NumericSink sink(24000);
    NoFace no_face;
    Printer printer(options.events);
    auto *microphone = console ? console->input() : nullptr;
    auto *speaker = console ? console->output() : nullptr;
    auto *face = console ? console->face() : nullptr;

    app::Robot::Config config;
    config.link.endpoint = endpoint(options);
    config.link.bearer = std::move(inputs.bearer);
    config.link.up_ms = options.up_ms;
    config.link.down_ms = options.down_ms;
    config.link.resume = options.resume;
    config.link.follow = options.follow;
    config.link.manual = options.manual;
    config.steps = std::move(inputs.steps);
    config.seed = options.seed.value_or(1);
    config.tail_ms = options.tail_ms;
    config.run_ms = options.run_ms;
    config.battery = options.battery;
    const auto robot = std::make_unique<app::Robot>(
        app::Robot::Parts{network, clock, microphone ? *microphone : track,
                          speaker ? *speaker : static_cast<audio::Output &>(sink), printer,
                          face ? *face : no_face, microphone ? nullptr : &track, slot(0), slot(1)},
        std::move(config), random_source(options.seed));
    robot->start();
    const bool closed = drive(*robot, console.get(), clock, network);
    const int code = closed ? exit_code(robot->outcome()) : stuck;
    report(*robot, clock.now().us, code);
    if (!closed) {
        std::_Exit(code); // Destruction would wait for loans that never return.
    }
    return code;
}
} // namespace

int main(int argc, char **argv) {
    app::Options options;
    const auto problem = app::parse_options({argv + 1, argv + argc}, options);
    if (!problem.empty()) {
        return fail(usage, problem + ", see --help");
    }
    if (options.help) {
        std::fputs(app::usage_text, stderr);
        std::fputs(app::output_text, stderr);
        return success;
    }
    auto inputs = app::load_inputs(options);
    if (!inputs.error.empty()) {
        return fail(setup, inputs.error);
    }
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    return run(options, std::move(inputs));
}
