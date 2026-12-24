#ifndef MIKROBI_HOST_APP_ROBOT_HPP
#define MIKROBI_HOST_APP_ROBOT_HPP

#include <algorithm>
#include <cstdint>
#include <random>

#include "media.hpp"
#include "mikrobi/app/mood.hpp"
#include "scenario.hpp"
#include "track.hpp"

namespace mikrobi::app {

enum class Outcome : std::uint8_t {
    running,
    completed, // The scenario or the user ended the run.
    denied,    // The server or its certificate was refused, or it refused this robot.
    timed_out, // A wait of the scenario or the whole run took too long.
};

// The sim has a volume that nobody hears, and the battery that a test gives it.
struct SimDevice final : tools::Device {
    tools::State state() const noexcept override { return now; }
    void set_volume(std::uint8_t percent, std::uint32_t job) noexcept override {
        now.volume = std::max<std::uint8_t>(percent, 10); // As the button of the T25S.
        latest = job;
    }
    std::uint32_t done() const noexcept override { return latest; }
    tools::Tuning &tuning() noexcept override { return hearing; }
    bool talking() const noexcept override { return talks; }
    tools::State now{50, {}, false};
    std::uint32_t latest = 0;
    tools::Tuning hearing{{}}; // Without wake phrases.
    bool talks = false;
};

// One sim robot. A single owner calls poll at least every 10 ms and whenever next_due has passed
// or the socket is ready. Every callback, fence and write happens inside those calls.
class Robot {
  public:
    struct Parts {
        hal::Network &network;
        const hal::MonotonicClock &clock;
        audio::Input &input;
        audio::Output &output;
        Observer &observer;
        Face &face;
        Track *track = nullptr; // Where clips are spoken, absent with a real microphone.
        wss::Slot tx;
        wss::Slot rx;
    };
    struct Config {
        Link::Config link;
        std::vector<Step> steps;               // Empty for an interactive run.
        std::uint32_t seed = 1;                // Scenario jitter only.
        std::uint32_t tail_ms = 200;           // Acoustic tail after playback.
        std::optional<std::uint8_t> battery{}; // In percent, on battery.
        std::uint64_t run_ms = 0;              // End the run after this time, zero for no limit.
    };
    Robot(const Parts &parts, Config config, Link::Random random);

    void start() noexcept { link_.start(); }
    // False once everything is closed. Keep calling until then, whatever the outcome is.
    bool poll() noexcept;
    void quit(Outcome why = Outcome::completed) noexcept;

    Link &link() noexcept { return link_; }
    const Link &link() const noexcept { return link_; }
    const Media &media() const noexcept { return media_; }
    const tools::Tuning &hearing() const noexcept { return device_.hearing; }
    std::uint8_t volume() const noexcept { return device_.now.volume; }
    Outcome outcome() const noexcept { return outcome_; }
    std::size_t steps_done() const noexcept { return step_; }
    // Steps that could not do anything, such as a press without a session.
    std::uint32_t steps_ignored() const noexcept { return ignored_; }
    Expression expression() const noexcept { return expression_; }
    // The next time that needs a poll without socket activity.
    std::uint64_t next_due() const noexcept;

  private:
    void run() noexcept;
    void tune() noexcept;
    bool act(const Step &step) noexcept;
    bool wait(const Step &step) noexcept;
    bool press(const Step &step) noexcept;
    bool holds(Step::For condition) const noexcept;
    void show() noexcept;

    const hal::MonotonicClock &clock_;
    Observer &observer_;
    Face &face_;
    Track *const track_;
    const Config config_;
    Media media_;
    SimDevice device_;
    tools::Registry tools_{device_};
    Link link_;
    std::minstd_rand random_;

    std::size_t step_ = 0;
    std::uint32_t ignored_ = 0;
    std::uint32_t replies_seen_ = 0; // Replies that an earlier step has accounted for.
    std::optional<std::uint64_t> step_end_us_;
    std::uint64_t next_audio_us_ = 0;
    Outcome outcome_ = Outcome::running;
    Expression expression_ = Expression::sleeping;
    Mood mood_;
    bool shown_ = false;
};

} // namespace mikrobi::app

#endif
