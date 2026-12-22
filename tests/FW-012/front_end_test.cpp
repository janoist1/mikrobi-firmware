#include "mikrobi/dsp/front_end.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include <doctest.h>

#include "allocation.hpp"

using namespace mikrobi::dsp;
using mikrobi::hal::Status;

namespace {

// Synthetic PCM16 limits, set before measurement. Coherent 50 Hz grid including
// DC, band edges and Nyquist. Bound phase error as well as pass-band amplitude.
constexpr double ripple_db = 0.02;      // Peak-to-peak, 0 to 6500 Hz.
constexpr double rejection_db = 60;     // Minimum, 8000 to 12000 Hz.
constexpr double level_error_db = 0.01; // Absolute error after gain, 1000 Hz.
constexpr double max_relative_rms_error = 0.001;
constexpr double tau = 6.283185307179586;

double tone(double hz, double sample, double rate) { return std::cos(tau * hz * sample / rate); }

Capture24 signal(double hz, double peak, int tick = 0) {
    Capture24 input{};
    for (unsigned i = 0; i < input.size(); ++i) {
        input[i] = static_cast<std::int16_t>(std::lround(peak * tone(hz, tick * 240.0 + i, 24000)));
    }
    return input;
}

struct Power {
    double reference{};
    double measured{};
    double error{};
};

Power measure(int hz, int peak, std::uint16_t gain_q8) {
    EnergyVad vad;
    FrontEnd stream(vad, {Source::capture24, Mode::speech, gain_q8});
    Power power;
    for (unsigned tick = 0; tick < 3; ++tick) {
        Frame out;
        REQUIRE(stream.process({tick * 240}, signal(hz, peak, static_cast<int>(tick)), out) ==
                Status::ok);
        if (tick == 0) {
            continue; // Exclude the zero-history transient.
        }
        for (unsigned i = 0; i < 160; ++i) {
            const double level = peak * gain_q8 / 256.0;
            const auto ideal = level * tone(hz, tick * 160.0 + i - 32, 16000);
            const double actual = out.speech[i];
            power.reference += ideal * ideal;
            power.measured += actual * actual;
            power.error += (actual - ideal) * (actual - ideal);
        }
    }
    return power;
}

} // namespace

TEST_CASE("pass band preserves amplitude and phase") {
    double low = 0;
    double high = 0;
    for (int hz = 0; hz <= 6500; hz += 50) {
        CAPTURE(hz);
        const auto power = measure(hz, 20000, 256);
        const auto db = 10 * std::log10(power.measured / power.reference);
        low = std::min(low, db);
        high = std::max(high, db);
        CHECK(std::sqrt(power.error / power.reference) <= max_relative_rms_error);
    }
    CHECK(high - low <= ripple_db);
}

TEST_CASE("stop band rejects aliases") {
    for (int hz = 8000; hz <= 12000; hz += 50) {
        CAPTURE(hz);
        const auto power = measure(hz, 20000, 256);
        // Use the input sinusoid's RMS, including at the output Nyquist limit.
        const auto input_power = 320.0 * 20000 * 20000 / (hz == 12000 ? 1 : 2);
        CHECK(power.measured <= input_power * std::pow(10.0, -rejection_db / 10));
    }
}

TEST_CASE("calibrated tone tracks fractional gain") {
    const auto power = measure(1000, 8000, 384);
    CHECK(std::abs(10 * std::log10(power.measured / power.reference)) <= level_error_db);
}

TEST_CASE("ten seconds keep both clocks after the FIR delay") {
    EnergyVad vad;
    FrontEnd stream(vad);
    REQUIRE(stream.delay().value == 32);
    const auto input = signal(1000, 12000);
    std::uint64_t count = 0;
    for (unsigned tick = 0; tick <= 1000; ++tick) {
        Frame out;
        REQUIRE(stream.process({tick * 240}, input, out) == Status::ok);
        REQUIRE(out.first.value == tick * 160);
        REQUIRE_FALSE(out.discontinuity);
        REQUIRE(out.wake == out.speech);
        REQUIRE(stream.next().value == (tick + 1) * 160);
        for (unsigned i = 0; i < 160; ++i) {
            if (out.first.value + i >= 32 && count < 160000) {
                const auto expected = 12000 * tone(1000, static_cast<double>(count), 16000);
                // Only the first half impulse response lacks prior input.
                if (count >= 32) {
                    REQUIRE(std::abs(out.wake[i] - expected) <= 4);
                }
                ++count;
            }
        }
        if (tick == 999) {
            CHECK(stream.next().value == 160000);
            CHECK(count == 160000 - 32);
        }
    }
    CHECK(count == 160000);
    CHECK(stream.dropped_blocks() == 0);
}

TEST_CASE("impulses cross block boundaries at the stated delay") {
    for (unsigned offset : {237U, 238U, 239U}) {
        EnergyVad vad;
        FrontEnd stream(vad);
        Capture24 input{};
        input[offset] = 30000;
        Frame out;
        REQUIRE(stream.process({0}, input, out) == Status::ok);
        REQUIRE(stream.process({240}, Capture24{}, out) == Status::ok);
        const auto peak = std::max_element(out.wake.begin(), out.wake.end());
        CHECK(peak - out.wake.begin() == (offset * 2 + 1) / 3 + 32 - 160);
        CHECK(*peak > 14000);
        CHECK(out.wake.back() == 0);
    }
}

TEST_CASE("wake precedes gain and reference bypasses it") {
    EnergyVad speech_vad;
    EnergyVad reference_vad;
    FrontEnd speech(speech_vad, {Source::capture24, Mode::speech, 512});
    FrontEnd reference(reference_vad, {Source::capture24, Mode::reference, 512});
    const auto input = signal(1000, 20000);
    Frame gained;
    Frame bypass;
    for (unsigned tick = 0; tick < 2; ++tick) {
        REQUIRE(speech.process({tick * 240}, input, gained) == Status::ok);
        REQUIRE(reference.process({tick * 240}, input, bypass) == Status::ok);
    }
    CHECK(gained.wake == bypass.wake);
    CHECK(bypass.speech == bypass.wake);
    CHECK(bypass.gain_clips == 0);
    CHECK(gained.wake[0] == doctest::Approx(20000).epsilon(0.0002));
    CHECK(gained.speech[0] == 32767);
    CHECK(gained.speech[8] == -32768);
    CHECK(gained.gain_clips == 60);
    CHECK(gained.fir_clips == 0);
    CHECK(gained.input_rails == 0);
}

TEST_CASE("native gain rounds ties and counts only true clamps") {
    EnergyVad vad;
    FrontEnd stream(vad, {Source::native16, Mode::speech, 384});
    Block16 input{1, -1, 2, -2, 21845, -21845, -21846, 32767, -32768};
    const Block16 expected{2, -2, 3, -3, 32767, -32768, -32768, 32767, -32768};
    Frame out;
    REQUIRE(stream.process({0}, input, out) == Status::ok);
    CHECK(stream.delay().value == 0);
    CHECK(out.wake == input);
    CHECK(out.speech == expected);
    CHECK(out.gain_clips == 4);
    CHECK(out.input_rails == 2);
    CHECK(out.fir_clips == 0);
    REQUIRE(stream.process({160}, Block16{}, out) == Status::ok);
    CHECK(out.first.value == 160);
    CHECK(out.gain_clips == 0);
    CHECK(out.input_rails == 0);
    CHECK(out.speech == Block16{});
}

TEST_CASE("FIR overshoot saturates independently of gain") {
    for (const auto rail : std::array<std::int16_t, 2>{32767, -32768}) {
        EnergyVad vad;
        FrontEnd stream(vad);
        Capture24 input;
        input.fill(rail);
        Frame out;
        REQUIRE(stream.process({0}, input, out) == Status::ok);
        CHECK(out.input_rails == 240);
        CHECK(out.fir_clips == 13); // Q20 step response, counted before saturation.
        CHECK(out.gain_clips == 0);
        CHECK(out.wake[33] == rail);
        REQUIRE(stream.process({240}, input, out) == Status::ok);
        CHECK(out.fir_clips == 0);
        CHECK(std::all_of(out.wake.begin(), out.wake.end(), [rail](auto s) { return s == rail; }));
    }
}

TEST_CASE("energy threshold and hangover include equality") {
    EnergyVad vad(100, 2);
    Block16 quiet;
    quiet.fill(99);
    Block16 edge;
    edge.fill(-100);
    CHECK_FALSE(vad.update(quiet));
    CHECK(vad.update(edge));
    CHECK(vad.update(quiet));
    CHECK(vad.update(edge));
    CHECK(vad.update(quiet));
    CHECK(vad.update(quiet));
    CHECK_FALSE(vad.update(quiet));
    Block16 loud;
    loud.fill(-32768);
    EnergyVad full_scale(32768, 0);
    CHECK(full_scale.update(loud));
    loud[0] = 32767;
    CHECK_FALSE(full_scale.update(loud));
    Block16 pulse{};
    pulse[0] = 1300; // RMS above 100 despite a mean magnitude below 9.
    CHECK(vad.update(pulse));
    vad.reset();
    CHECK_FALSE(vad.update(quiet));
}

TEST_CASE("quiet voiced harmonics and pauses never gate PCM") {
    EnergyVad vad(100, 2);
    Block16 previous;
    previous.fill(1000);
    REQUIRE(vad.update(previous)); // Reusing a detector must start a fresh generation.
    FrontEnd stream(vad, {Source::capture24, Mode::speech, 512});
    Capture24 vowel{};
    for (unsigned i = 0; i < vowel.size(); ++i) {
        vowel[i] = static_cast<std::int16_t>(std::lround(
            90 * tone(200, i, 24000) + 40 * tone(600, i, 24000) + 30 * tone(1200, i, 24000)));
    }
    Frame out;
    REQUIRE(stream.process({0}, signal(1000, 20), out) == Status::ok);
    CHECK_FALSE(out.voiced);
    CHECK(out.speech[80] == 40);
    REQUIRE(stream.process({240}, vowel, out) == Status::ok);
    CHECK(out.voiced);
    for (unsigned tick = 2; tick < 6; ++tick) {
        REQUIRE(stream.process({tick * 240}, Capture24{}, out) == Status::ok);
        CHECK(out.voiced == (tick < 4));
        CHECK(out.first.value == tick * 160);
        if (tick >= 3) {
            CHECK(out.speech == Block16{});
        }
    }
    CHECK(stream.dropped_blocks() == 0);
}

TEST_CASE("capture gaps purge filter tail and hangover") {
    EnergyVad vad;
    FrontEnd stream(vad);
    Frame out;
    REQUIRE(stream.process({0}, signal(1000, 9000), out) == Status::ok);
    REQUIRE(out.voiced);
    REQUIRE(stream.process({720}, Capture24{}, out) == Status::ok);
    CHECK(out.first.value == 480);
    CHECK(stream.next().value == 640);
    CHECK(stream.dropped_blocks() == 2);
    CHECK(out.discontinuity);
    CHECK(out.wake == Block16{});
    CHECK_FALSE(out.voiced);
    REQUIRE(stream.process({960}, Capture24{}, out) == Status::ok);
    CHECK_FALSE(out.discontinuity);
    CHECK(stream.dropped_blocks() == 2);
}

TEST_CASE("full consumer drops ticks without replay or clock compression") {
    EnergyVad vad;
    FrontEnd stream(vad);
    Frame slot;
    // A one-frame consumer holds its only slot through two more arrivals.
    REQUIRE(stream.process({0}, signal(1000, 9000), slot) == Status::ok);
    REQUIRE(stream.drop({240}) == Status::ok);
    CHECK(stream.next().value == 320);
    CHECK(stream.dropped_blocks() == 1);
    REQUIRE(stream.drop({480}) == Status::ok);
    CHECK(stream.next().value == 480);
    CHECK(stream.dropped_blocks() == 2);
    CHECK(stream.drop({480}) == Status::stale);
    CHECK(slot.first.value == 0);
    CHECK(slot.voiced);
    REQUIRE(stream.process({720}, Capture24{}, slot) == Status::ok);
    CHECK(slot.discontinuity);
    CHECK(slot.first.value == 480);
    CHECK_FALSE(slot.voiced);
    CHECK(slot.wake == Block16{});
    REQUIRE(stream.drop({1440}) == Status::ok);
    CHECK(stream.next().value == 1120);
    CHECK(stream.dropped_blocks() == 5);
}

TEST_CASE("invalid and stale input leave state and output reusable") {
    EnergyVad vad;
    FrontEnd stream(vad);
    Frame out;
    REQUIRE(stream.process({0}, signal(1000, 9000), out) == Status::ok);
    const auto saved = out;
    CHECK(stream.process({0}, Capture24{}, out) == Status::stale);
    CHECK(stream.process({241}, Capture24{}, out) == Status::invalid);
    CHECK(stream.drop({481}) == Status::invalid);
    CHECK(stream.process({480}, Block16{}, out) == Status::invalid);
    constexpr auto last = std::numeric_limits<std::uint64_t>::max() / 240 * 240;
    CHECK(stream.process({last}, Capture24{}, out) == Status::invalid);
    CHECK(stream.next().value == 160);
    CHECK(stream.dropped_blocks() == 0);
    CHECK(out.wake == saved.wake);
    CHECK(out.speech == saved.speech);
    CHECK(out.voiced);
    REQUIRE(stream.process({240}, Capture24{}, out) == Status::ok);
    CHECK(out.voiced);
    CHECK(out.wake[0] > 8900);
    CHECK_FALSE(out.discontinuity);
    REQUIRE(stream.process({last - 240}, Capture24{}, out) == Status::ok);
    CHECK(stream.next().value == last / 240 * 160);
    CHECK(stream.dropped_blocks() == last / 240 - 3);
    CHECK(out.discontinuity);
}

TEST_CASE("native clocks isolate generations and large gaps") {
    EnergyVad first;
    EnergyVad second;
    FrontEnd a(first, {Source::native16});
    FrontEnd b(second, {Source::native16});
    Frame out;
    Block16 high;
    high.fill(2000);
    REQUIRE(a.process({0}, high, out) == Status::ok);
    REQUIRE(b.process({320}, Block16{}, out) == Status::ok);
    CHECK_FALSE(out.voiced);
    CHECK(out.discontinuity);
    CHECK(b.dropped_blocks() == 2);
    CHECK(a.dropped_blocks() == 0);
    CHECK(a.process({480}, Capture24{}, out) == Status::invalid);
    REQUIRE(a.process({160}, Block16{}, out) == Status::ok);
    CHECK(out.voiced);
    CHECK_FALSE(out.discontinuity);
    constexpr auto last = std::numeric_limits<std::uint64_t>::max() / 160 * 160;
    REQUIRE(b.drop({last - 160}) == Status::ok);
    CHECK(b.drop({last}) == Status::invalid);
    CHECK(b.next().value == last);
    CHECK(b.dropped_blocks() == last / 160 - 1);
}

TEST_CASE("steady blocks and losses allocate nothing") {
    EnergyVad vad;
    FrontEnd stream(vad);
    Frame out;
    const auto input = signal(1000, 9000);
    const auto before = mikrobi::test::allocation_count();
    bool ok = true;
    for (unsigned tick = 0; tick < 100; ++tick) {
        const mikrobi::hal::SamplePosition first{tick * 240};
        const auto status = tick % 7 == 0 ? stream.drop(first) : stream.process(first, input, out);
        ok = ok && status == Status::ok;
    }
    const auto after = mikrobi::test::allocation_count();
    CHECK(ok);
    CHECK(after == before);
}
