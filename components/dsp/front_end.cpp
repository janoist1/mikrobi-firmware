#include "mikrobi/dsp/front_end.hpp"

#include <algorithm>
#include <limits>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::dsp {
namespace {

// 193 taps at 48 kHz, symmetric about n=96 (32 output samples). For k=n-96,
// sinc(2*7250*k/48000) times 0.42+0.5*cos(pi*k/96)+0.08*cos(2*pi*k/96).
// Split by parity, normalize each phase to unity DC and round to Q20.
// Assign the rounding residual to the central tap or central pair. Only
// the outer-to-inner half of each phase is stored. Both L1 norms are < 2.2.
constexpr std::array<std::int32_t, 49> even{
    0,     3,     -7,     -14,   46,    -5,     -107,    109,    113,   -293,
    50,    441,   -436,   -337,  924,   -220,   -1174,   1215,   733,   -2249,
    683,   2555,  -2826,  -1322, 4728,  -1742,  -4911,   5863,   2074,  -9067,
    3937,  8745,  -11382, -2896, 16633, -8394,  -15214,  21944,  3648,  -31512,
    18629, 28834, -48234, -4178, 78363, -60841, -100882, 315505, 633512};
constexpr std::array<std::int32_t, 48> odd{
    1,    2,     -18,    13,     48,    -81,    -32,    193,   -107,   -249,    385,   90,
    -677, 398,   702,    -1128,  -145,  1715,   -1098,  -1548, 2666,   108,     -3664, 2570,
    2950, -5544, 216,    7037,   -5414, -5106,  10654,  -1212, -12723, 10787,   8410,  -19932,
    3736, 23047, -21851, -14261, 40099, -10823, -48860, 55328, 32876,  -131980, 64338, 542372};

constexpr auto low = std::numeric_limits<std::int16_t>::min();
constexpr auto high = std::numeric_limits<std::int16_t>::max();

template <typename Block> std::uint16_t rails(const Block &input) noexcept {
    return static_cast<std::uint16_t>(std::count_if(
        input.begin(), input.end(), [](auto sample) { return sample == low || sample == high; }));
}

// Round nearest with ties away from zero before counting out-of-range values.
std::int16_t pcm(std::int64_t value, int scale, std::uint16_t &clips) noexcept {
    const auto rounded = (value + (value < 0 ? -scale / 2 : scale / 2)) / scale;
    if (rounded < low || rounded > high) {
        ++clips;
        return rounded < low ? low : high;
    }
    return static_cast<std::int16_t>(rounded);
}

} // namespace

FrontEnd::FrontEnd(Vad &vad, Settings settings) noexcept : vad_(vad), settings_(settings) {
    vad_.reset();
}

hal::Status FrontEnd::advance(hal::SamplePosition first, bool discard) noexcept {
    MIKROBI_INVARIANT(next_.value % 160 == 0 && dropped_ <= next_.value / 160);
    const auto width = settings_.source == Source::capture24 ? 240U : 160U;
    hal::SamplePosition end;
    if (first.value % width != 0 || !hal::advance(first, {width}, end)) {
        return hal::Status::invalid;
    }
    const auto tick = first.value / width;
    if (tick < next_.value / 160) {
        return hal::Status::stale;
    }
    MIKROBI_REQUIRE(tick >= next_.value / 160);
    const auto missing = tick - next_.value / 160 + (discard ? 1U : 0U);
    if (missing > 0) {
        dropped_ += missing;
        gap_ = true;
        window_.fill(0);
        vad_.reset();
    }
    next_.value = end.value / width * 160;
    MIKROBI_ENSURE(next_.value == (tick + 1) * 160);
    MIKROBI_ENSURE(dropped_ <= next_.value / 160);
    MIKROBI_ENSURE(!discard || gap_);
    return hal::Status::ok;
}

hal::Status FrontEnd::drop(hal::SamplePosition first) noexcept { return advance(first, true); }

void FrontEnd::convert(const Capture24 &input, Frame &out) noexcept {
    std::copy(input.begin(), input.end(), window_.begin() + 96);
    out.fir_clips = 0;
    // At 48 kHz output pair j uses instants 6j and 6j+3. The newest
    // real input samples are 3j and 3j+1. Fold symmetric pairs before MAC.
    for (unsigned j = 0; j < 80; ++j) {
        const auto *x = window_.data() + 3 * j;
        std::int64_t a = std::int64_t{even.back()} * x[48];
        std::int64_t b = 0;
        for (unsigned i = 0; i < odd.size(); ++i) {
            a += std::int64_t{even[i]} * (x[i] + x[96 - i]);
            b += std::int64_t{odd[i]} * (x[2 + i] + x[97 - i]);
        }
        out.wake[2 * j] = pcm(a, 1 << 20, out.fir_clips);
        out.wake[2 * j + 1] = pcm(b, 1 << 20, out.fir_clips);
    }
    std::copy(input.end() - 96, input.end(), window_.begin());
}

void FrontEnd::finish(Frame &out) noexcept {
    MIKROBI_REQUIRE(next_.value >= 160);
    out.first.value = next_.value - 160;
    out.discontinuity = gap_;
    gap_ = false;
    out.gain_clips = 0;
    const auto gain = settings_.mode == Mode::reference ? 256 : settings_.gain_q8;
    for (unsigned i = 0; i < out.wake.size(); ++i) {
        out.speech[i] = pcm(std::int64_t{out.wake[i]} * gain, 256, out.gain_clips);
    }
    out.voiced = vad_.update(out.speech);
    MIKROBI_ENSURE(out.first.value + out.speech.size() == next_.value);
    MIKROBI_ENSURE(out.fir_clips <= out.wake.size() && out.gain_clips <= out.speech.size());
    MIKROBI_ENSURE(settings_.mode != Mode::reference || out.wake == out.speech);
}

hal::Status FrontEnd::process(hal::SamplePosition first, const Capture24 &input,
                              Frame &out) noexcept {
    if (settings_.source != Source::capture24) {
        return hal::Status::invalid;
    }
    const auto status = advance(first, false);
    if (status == hal::Status::ok) {
        out.input_rails = rails(input);
        convert(input, out);
        finish(out);
    }
    return status;
}

hal::Status FrontEnd::process(hal::SamplePosition first, const Block16 &input,
                              Frame &out) noexcept {
    if (settings_.source != Source::native16) {
        return hal::Status::invalid;
    }
    const auto status = advance(first, false);
    if (status == hal::Status::ok) {
        out.input_rails = rails(input);
        out.wake = input;
        out.fir_clips = 0;
        finish(out);
    }
    return status;
}

} // namespace mikrobi::dsp
