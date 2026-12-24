#ifndef MIKROBI_AUDIO_DRIVER_ES8388_HPP
#define MIKROBI_AUDIO_DRIVER_ES8388_HPP

#include "mikrobi/board/i2c_bus.hpp"

#include <atomic>
#include <cstdint>

namespace mikrobi::audio::driver {

// Set-up of the ES8388 as I2S slave with 16 bits and a master clock of 256 times the sample rate.
// Every call blocks on I2C, so none of them is for a running audio task. One task at a time, apart
// from `attenuate` and `check`. In internal RAM, because of the atomic.
class Es8388 {
  public:
    static constexpr std::uint8_t max_attenuation = 192; // In half dB: -96 dB.

    Es8388(board::I2cBus &bus, std::uint8_t address) noexcept : bus_(bus), address_(address) {}

    // ok if the chip answers.
    hal::Status probe() noexcept;
    // Sets everything and powers both directions up. The output stays muted.
    hal::Status start() noexcept;
    // Mutes and powers down. Tries every step and returns the first error.
    hal::Status stop() noexcept;
    hal::Status mute(bool on) noexcept;
    // Volume in half dB below full scale. `start` keeps it. Any task may call it, but a `start`
    // that runs at the same time can win. So repeat it after the start.
    hal::Status attenuate(std::uint8_t half_db) noexcept;
    // Whether the chip still has the power and the sound that `start` and `mute(false)` gave it.
    // `unavailable` after a reset of the chip, any other error if it does not answer. Reads four
    // registers and writes nothing. Any task may call it, but the result only counts if the owner
    // did not start or stop the chip meanwhile.
    hal::Status check() noexcept;

  private:
    hal::Status write(std::uint8_t number, std::uint8_t value) noexcept;
    hal::Status read(std::uint8_t number, std::uint8_t &value) noexcept;

    board::I2cBus &bus_;
    const std::uint8_t address_;
    std::atomic<std::uint8_t> attenuation_{max_attenuation}; // As after a reset of the chip.
};

} // namespace mikrobi::audio::driver

#endif
