#include "mikrobi/audio/driver/es8388.hpp"

// Sources, both by Everest Semiconductor: the ES8388 datasheet, revision 5.0 of July 2018, for the
// meaning of each bit, and the ES8388 user guide of 2011-06-17, chapter 10, for the order and the
// values. Different from 10.1: words of 16 bits and not 24, the mute at the begin, and the ADC mute
// of 10.2, because 10.5 sets it. Automatic level control stays off, as after a reset.

namespace mikrobi::audio::driver {
using hal::Status;

namespace {
constexpr std::uint32_t transfer_limit_us = 20'000;

struct Setting {
    std::uint8_t number;
    std::uint8_t value;
};

constexpr std::uint8_t chip_power = 0x02;
constexpr std::uint8_t adc_power = 0x03;
constexpr std::uint8_t dac_power = 0x04;
constexpr std::uint8_t adc_mute = 0x0f;
constexpr std::uint8_t dac_mute = 0x19;
constexpr std::uint8_t left_volume = 0x1a;
constexpr std::uint8_t right_volume = 0x1b;

constexpr std::uint8_t digital_off = 0xf3;
constexpr std::uint8_t digital_on = 0x00;
constexpr std::uint8_t muted = 0x36; // Soft ramp of 0.5 dB per 4 frames, here 32 ms for 96 dB.
constexpr std::uint8_t audible = 0x32;
constexpr std::uint8_t output_0_db = 0x1e;
constexpr std::uint8_t adc_on = 0x00;
constexpr std::uint8_t dac_on = 0x3c;

// User guide 10.1, up to the volume.
constexpr Setting power_up[]{
    {dac_mute, muted},         // First, because the chip starts without mute.
    {0x08, 0x00},              // I2S slave.
    {chip_power, digital_off}, //
    {0x2b, 0x80},              // Both directions share the word clock.
    {0x00, 0x05},              // Play and record, reference on.
    {0x01, 0x40},              // Analog part and bias on.
    {adc_power, adc_on},       // Inputs, ADC and microphone bias on.
    {dac_power, dac_on},       // DAC and all four outputs on.
    {0x0a, 0x00},              // Inputs LIN1 and RIN1.
    {0x09, 0x88},              // Microphone amplifier 24 dB, its maximum.
    {0x0c, 0x0c},              // ADC: I2S, 16 bits.
    {0x0d, 0x02},              // Master clock 256 times the sample rate.
    {0x10, 0x00},              // ADC volume 0 dB, left.
    {0x11, 0x00},              // Right.
    {adc_mute, 0x30},          // Not muted. A stop mutes it.
    {0x17, 0x18},              // DAC: I2S, 16 bits.
    {0x18, 0x02},              // Master clock 256 times the sample rate.
};
// User guide 10.1, from the volume to the end. The volume of the four outputs is analog.
constexpr Setting route[]{
    {0x26, 0x00},
    {0x27, 0xb8},
    {0x28, 0x38},
    {0x29, 0x38},
    {0x2a, 0xb8}, // Each DAC to its own mixer, no input to the output.
    {0x2e, output_0_db},
    {0x2f, output_0_db},
    {0x30, output_0_db},
    {0x31, output_0_db},
    {chip_power, digital_on},
};
// A chip that runs with sound. A reset powers the first three down.
constexpr Setting running[]{
    {chip_power, digital_on},
    {adc_power, adc_on},
    {dac_power, dac_on},
    {dac_mute, audible},
};
// User guide 10.5.
constexpr Setting power_down[]{
    {adc_mute, 0x34},  {dac_mute, muted}, {chip_power, digital_off},
    {adc_power, 0xfc}, {dac_power, 0xc0},
};
} // namespace

Status Es8388::write(std::uint8_t number, std::uint8_t value) noexcept {
    const std::uint8_t data[]{number, value};
    return bus_.transfer(address_, data, sizeof(data), nullptr, 0, transfer_limit_us);
}

Status Es8388::read(std::uint8_t number, std::uint8_t &value) noexcept {
    return bus_.transfer(address_, &number, 1, &value, 1, transfer_limit_us);
}

Status Es8388::probe() noexcept {
    std::uint8_t value{};
    return read(0x00, value);
}

Status Es8388::check() noexcept {
    for (const auto &setting : running) {
        std::uint8_t value{};
        const auto status = read(setting.number, value);
        if (status != Status::ok) {
            return status;
        }
        if (value != setting.value) {
            return Status::unavailable;
        }
    }
    return Status::ok;
}

Status Es8388::start() noexcept {
    for (const auto &setting : power_up) {
        const auto status = write(setting.number, setting.value);
        if (status != Status::ok) {
            return status;
        }
    }
    const auto status = attenuate(attenuation_.load(std::memory_order_relaxed));
    if (status != Status::ok) {
        return status;
    }
    for (const auto &setting : route) {
        const auto routed = write(setting.number, setting.value);
        if (routed != Status::ok) {
            return routed;
        }
    }
    return Status::ok;
}

Status Es8388::stop() noexcept {
    auto result = Status::ok;
    for (const auto &setting : power_down) {
        const auto status = write(setting.number, setting.value);
        result = result == Status::ok ? status : result;
    }
    return result;
}

Status Es8388::mute(bool on) noexcept { return write(dac_mute, on ? muted : audible); }

Status Es8388::attenuate(std::uint8_t half_db) noexcept {
    if (half_db > max_attenuation) {
        return Status::invalid;
    }
    attenuation_.store(half_db, std::memory_order_relaxed);
    const auto status = write(left_volume, half_db);
    return status == Status::ok ? write(right_volume, half_db) : status;
}

} // namespace mikrobi::audio::driver
