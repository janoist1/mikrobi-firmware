#ifndef MIKROBI_MAIN_BOARD_ADC_SUPPLY_HPP
#define MIKROBI_MAIN_BOARD_ADC_SUPPLY_HPP

#include "mikrobi/power/battery.hpp"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_oneshot.h"

namespace mikrobi::board {

// The two voltages of the battery circuit on the first converter, with the factory calibration of
// the chip. For one task. A read takes well under a millisecond.
class AdcSupply final : public power::Supply {
  public:
    // Once. False: every read fails, and the robot shows no battery.
    bool start() noexcept;
    bool read(power::Sample &sample) noexcept override;

  private:
    bool read(adc_channel_t channel, std::uint16_t &millivolts) noexcept;

    adc_oneshot_unit_handle_t unit_{};
    adc_cali_handle_t calibration_{}; // Null until everything is ready.
    adc_channel_t battery_{};
    adc_channel_t reference_{};
};

} // namespace mikrobi::board

#endif
