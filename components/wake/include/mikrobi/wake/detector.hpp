#ifndef MIKROBI_WAKE_DETECTOR_HPP
#define MIKROBI_WAKE_DETECTOR_HPP

#include <array>
#include <cstdint>
#include <optional>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/wake/engine.hpp"

namespace mikrobi::wake {

constexpr unsigned max_models = 2;
constexpr unsigned max_window = 16;
constexpr unsigned max_gain = 16;

// When the probabilities of one model are a hit: their mean over the latest `window` steps is
// above the cutoff.
struct Rule {
    float cutoff = 1;
    std::uint8_t window = 1; // 1 to max_window
};
using Rules = std::array<Rule, max_models>;

struct Hit {
    std::uint8_t model{};
    float score{};       // The mean that passed.
    std::uint64_t end{}; // Of the block that made it, on the capture clock.
};

// Of one model, since the last look.
struct Stats {
    std::uint32_t runs{}, failures{};
    std::uint64_t total_us{};
    std::uint32_t max_us{};
    float peak{}; // The highest mean, which is what the cutoff is compared with.
};

// Turns the capture into detections. The blocks have a gap while the robot speaks or an upload is
// open, and when this task was too slow. Nothing from before a gap may count, so it starts afresh.
class Detector {
  public:
    // The tail of a phrase must not hit twice.
    static constexpr std::uint64_t refractory = 16'000;

    // `gain` is applied to the models' copy only, with saturation. No other processing: noise
    // suppression in front of the front end is known to ruin the detection.
    Detector(Engine &engine, const Rules &rules, unsigned gain,
             const hal::MonotonicClock &clock) noexcept;

    // Between two blocks. A new gain starts afresh, because no window may mix two levels.
    void set_gain(unsigned gain) noexcept;
    void set_cutoff(unsigned model, float cutoff) noexcept;

    std::optional<Hit> hear(std::uint64_t first, const Block &pcm) noexcept;

    // And starts the count anew.
    Stats take_stats(unsigned model) noexcept;
    std::uint32_t restarts() const noexcept { return restarts_; }

  private:
    struct Window {
        std::array<float, max_window> values{};
        std::uint8_t next = 0, filled = 0;
    };

    void restart() noexcept;
    std::optional<float> run(unsigned model) noexcept;

    Engine &engine_;
    Rules rules_;
    std::int32_t gain_;
    const hal::MonotonicClock &clock_;
    std::array<Window, max_models> windows_{};
    std::array<Stats, max_models> stats_{};
    Block loud_{};
    std::optional<std::uint64_t> next_;
    std::uint64_t deaf_until_ = 0;
    std::uint32_t restarts_ = 0;
};

} // namespace mikrobi::wake

#endif
