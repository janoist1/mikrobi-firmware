#include "mikrobi/wake/detector.hpp"

#include <algorithm>
#include <limits>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::wake {

Detector::Detector(Engine &engine, const Rules &rules, unsigned gain,
                   const hal::MonotonicClock &clock) noexcept
    : engine_(engine), rules_(rules), gain_(static_cast<std::int32_t>(gain)), clock_(clock) {
    MIKROBI_REQUIRE(engine.models() <= max_models && gain >= 1 && gain <= max_gain);
    for (const auto &rule : rules) {
        MIKROBI_REQUIRE(rule.window >= 1 && rule.window <= max_window);
    }
}

void Detector::restart() noexcept {
    engine_.reset();
    windows_ = {};
}

void Detector::set_gain(unsigned gain) noexcept {
    MIKROBI_REQUIRE(gain >= 1 && gain <= max_gain);
    if (gain_ != static_cast<std::int32_t>(gain)) {
        gain_ = static_cast<std::int32_t>(gain);
        restart();
    }
}

void Detector::set_cutoff(unsigned model, float cutoff) noexcept {
    MIKROBI_REQUIRE(model < max_models);
    rules_[model].cutoff = cutoff;
}

// The mean over a full window. None while the window fills or after a failure.
std::optional<float> Detector::run(unsigned model) noexcept {
    auto &stats = stats_[model];
    auto &window = windows_[model];
    const auto start = clock_.now().us;
    float probability = 0;
    const bool good = engine_.infer(model, probability);
    const auto took = clock_.now().us - start;
    ++stats.runs;
    stats.total_us += took;
    stats.max_us = std::max(stats.max_us, static_cast<std::uint32_t>(took));
    if (!good) {
        ++stats.failures;
        window = {};
        return std::nullopt;
    }
    const auto size = rules_[model].window;
    window.values[window.next] = probability;
    window.next = static_cast<std::uint8_t>((window.next + 1) % size);
    window.filled = static_cast<std::uint8_t>(std::min<int>(window.filled + 1, size));
    if (window.filled < size) {
        return std::nullopt;
    }
    float sum = 0;
    for (unsigned i = 0; i < size; ++i) {
        sum += window.values[i];
    }
    const auto mean = sum / static_cast<float>(size);
    stats.peak = std::max(stats.peak, mean);
    return mean;
}

std::optional<Hit> Detector::hear(std::uint64_t first, const Block &pcm) noexcept {
    const auto end = first + pcm.size();
    if (next_ != first) {
        restarts_ += next_ ? 1U : 0U;
        restart();
    }
    next_ = end;
    if (first < deaf_until_) {
        return std::nullopt;
    }
    std::transform(pcm.begin(), pcm.end(), loud_.begin(), [this](std::int16_t sample) {
        using Limits = std::numeric_limits<std::int16_t>;
        return static_cast<std::int16_t>(
            std::clamp<std::int32_t>(sample * gain_, Limits::min(), Limits::max()));
    });
    if (!engine_.hear(loud_)) {
        return std::nullopt;
    }
    std::optional<Hit> best;
    for (unsigned model = 0; model < engine_.models(); ++model) {
        const auto mean = run(model);
        if (mean && *mean > rules_[model].cutoff && (!best || *mean > best->score)) {
            best = Hit{static_cast<std::uint8_t>(model), *mean, end};
        }
    }
    if (best) {
        restart();
        deaf_until_ = end + refractory;
    }
    return best;
}

Stats Detector::take_stats(unsigned model) noexcept {
    MIKROBI_REQUIRE(model < max_models);
    const auto stats = stats_[model];
    stats_[model] = {};
    return stats;
}

} // namespace mikrobi::wake
