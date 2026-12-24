#ifndef MIKROBI_DSP_FRONT_END_HPP
#define MIKROBI_DSP_FRONT_END_HPP

#include <array>
#include <cstdint>
#include <numeric>

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/types.hpp"

namespace mikrobi::dsp {

using Capture24 = std::array<std::int16_t, 240>;
using Block16 = std::array<std::int16_t, 160>;

// One serialized stream per detector. Consume the entire speech block synchronously,
// without allocation or retaining a loan. Reset removes all evidence of earlier speech.
class Vad {
  public:
    virtual ~Vad() = default;
    virtual bool update(const Block16 &speech) noexcept = 0;
    virtual void reset() noexcept = 0;
};

// RMS >= threshold (PCM units) reloads the full hangover. Exactly that many
// subsequent below-threshold blocks remain voiced. A zero threshold always reports voiced.
class EnergyVad final : public Vad {
  public:
    explicit EnergyVad(std::uint16_t threshold = 128, std::uint16_t hangover = 8) noexcept
        : threshold_energy_(std::int64_t{160} * threshold * threshold), hangover_(hangover) {}

    bool update(const Block16 &speech) noexcept override {
        MIKROBI_INVARIANT(remaining_ <= hangover_);
        const auto energy =
            std::inner_product(speech.begin(), speech.end(), speech.begin(), std::int64_t{0});
        const bool active = energy >= threshold_energy_;
        const bool voiced = active || remaining_ > 0;
        if (active) {
            remaining_ = hangover_;
        } else if (remaining_ > 0) {
            --remaining_;
        }
        MIKROBI_ENSURE(remaining_ <= hangover_);
        return voiced;
    }

    void reset() noexcept override {
        remaining_ = 0;
        MIKROBI_ENSURE(remaining_ == 0);
    }

  private:
    const std::int64_t threshold_energy_;
    const std::uint16_t hangover_;
    std::uint16_t remaining_{};
};

enum class Source { capture24, native16 };
enum class Mode { speech, reference };

struct Settings {
    Source source = Source::capture24;
    Mode mode = Mode::speech;
    std::uint16_t gain_q8 = 256; // Unity at 256. Reference always bypasses gain.
};

struct Frame {
    hal::SamplePosition first{}; // 16 kHz output clock, including FIR delay.
    bool discontinuity{};        // First output after one or more missing blocks.
    Block16 wake{};              // Converted once, before speech gain.
    Block16 speech{};
    bool voiced{};               // Advisory only. Both branches always have 160 samples.
    std::uint16_t input_rails{}; // Captured extrema, distinct from actual clamps below.
    std::uint16_t fir_clips{};
    std::uint16_t gain_clips{};
};

// One instance per capture generation. The owner fences callbacks before entry,
// supplies an exclusive live Vad for the instance lifetime and serializes calls.
// All PCM is caller-owned and borrowed only until return. No queue or deferred work.
class FrontEnd {
  public:
    explicit FrontEnd(Vad &vad, Settings settings = {}) noexcept;
    FrontEnd(const FrontEnd &) = delete;
    FrontEnd &operator=(const FrontEnd &) = delete;

    // First is the generation-local INPUT sample index. Accept whole 10 ms ticks
    // starting at zero or later. A forward jump counts all missing ticks. Drop
    // also consumes the named tick without output (e.g. a full downstream pool).
    // Both losses clear FIR memory and hangover before the next delivered block.
    // Reject a wrong source, misalignment, overflow or stale tick without changing
    // state or the caller's frame. On success next() advances through the tick.
    hal::Status process(hal::SamplePosition first, const Capture24 &input, Frame &out) noexcept;
    hal::Status process(hal::SamplePosition first, const Block16 &input, Frame &out) noexcept;
    hal::Status drop(hal::SamplePosition first) noexcept;

    // For the blocks from here on.
    void set_gain(std::uint16_t q8) noexcept { settings_.gain_q8 = q8; }
    std::uint16_t gain_q8() const noexcept { return settings_.gain_q8; }

    hal::SamplePosition next() const noexcept { return next_; } // 16 kHz
    std::uint64_t dropped_blocks() const noexcept { return dropped_; }
    // Causal, zero history at startup and after loss. For a finite comparison,
    // feed one extra zero block and take [delay, delay + N) on the output clock.
    hal::SampleDuration delay() const noexcept {
        return {settings_.source == Source::capture24 ? 32U : 0U};
    }

  private:
    hal::Status advance(hal::SamplePosition first, bool discard) noexcept;
    void convert(const Capture24 &input, Frame &out) noexcept;
    void finish(Frame &out) noexcept;

    Vad &vad_;
    Settings settings_;
    hal::SamplePosition next_{};
    std::uint64_t dropped_{};
    bool gap_{};
    std::array<std::int16_t, 96 + 240> window_{};
};

} // namespace mikrobi::dsp

#endif
