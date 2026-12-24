#include "mikrobi/tools/tuning.hpp"

#include <algorithm>

namespace mikrobi::tools {
namespace {
constexpr auto relaxed = std::memory_order_relaxed;

// contracts/tools/tuning of the server repository. The engine of the wake models takes whole
// multiples only.
constexpr std::array<Limits, knobs> table{{
    {"speech_gain", "percent", 100, 1600, 50},
    {"hold", "ms", 100, 1000, 50},
    {"wake_gain", "percent", 100, 1600, 100},
    {"wake_a", "permille", 500, 990, 5},
    {"wake_b", "permille", 500, 990, 5},
    {"eyes", "style", 1, 2, 1},
    {"mouth", "style", 1, 2, 1},
    {"colors", "style", 1, 2, 1},
}};
} // namespace

Tuning::Tuning(const Values &usual) noexcept {
    for (std::size_t i = 0; i < knobs; ++i) {
        offer(static_cast<Knob>(i), usual[i]);
    }
}

void Tuning::offer(Knob knob, std::uint16_t usual) noexcept {
    const auto i = index(knob);
    applied_[i].store(usual, relaxed);
    wanted_[i].store(usual, relaxed);
    factory_[i].store(usual, relaxed);
}

// The value of the image is always allowed, wherever it lies.
std::optional<Limits> Tuning::limits(Knob knob) const noexcept {
    const auto usual = factory(knob);
    if (usual == 0) {
        return std::nullopt;
    }
    auto limits = table[index(knob)];
    limits.low = std::min(limits.low, usual);
    limits.high = std::max(limits.high, usual);
    return limits;
}

std::optional<Knob> Tuning::find(wire::Text name) const noexcept {
    for (std::size_t i = 0; i < knobs; ++i) {
        const auto knob = static_cast<Knob>(i);
        if (table[i].name == name && factory(knob) != 0) {
            return knob;
        }
    }
    return std::nullopt;
}

bool Tuning::allows(Knob knob, std::uint32_t value) const noexcept {
    const auto usual = factory(knob);
    const auto &range = table[index(knob)];
    return usual != 0 && (value == usual ||
                          (value >= range.low && value <= range.high && value % range.step == 0));
}

void Tuning::want(Knob knob, std::uint16_t value) noexcept {
    wanted_[index(knob)].store(value, relaxed);
}

void Tuning::want_factory() noexcept {
    for (std::size_t i = 0; i < knobs; ++i) {
        const auto usual = factory_[i].load(relaxed);
        if (usual != 0) { // Its owner may be about to offer it.
            wanted_[i].store(usual, relaxed);
        }
    }
}

void Tuning::took(Knob knob, std::uint16_t value) noexcept {
    applied_[index(knob)].store(value, relaxed);
}

bool Tuning::settled() const noexcept {
    for (std::size_t i = 0; i < knobs; ++i) {
        if (!settled(static_cast<Knob>(i))) {
            return false;
        }
    }
    return true;
}

// FNV-1a.
std::uint32_t Tuning::revision() const noexcept {
    std::uint32_t hash = 2166136261U;
    for (const auto &cell : wanted_) {
        const std::uint32_t value = cell.load(relaxed);
        hash = (hash ^ (value & 0xffU)) * 16777619U;
        hash = (hash ^ (value >> 8U)) * 16777619U;
    }
    return hash;
}

} // namespace mikrobi::tools
