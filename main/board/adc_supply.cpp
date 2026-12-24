#include "board/adc_supply.hpp"

#include "mikrobi/board/selected.hpp"

#include "esp_adc/adc_cali_scheme.h"

namespace mikrobi::board {

namespace {
constexpr auto unit = ADC_UNIT_1;
constexpr auto range = ADC_ATTEN_DB_12; // Up to about 3.1 V.

bool find(Pin pin, adc_channel_t &channel) {
    adc_unit_t found{};
    return adc_oneshot_io_to_channel(static_cast<int>(pin), &found, &channel) == ESP_OK &&
           found == unit;
}
} // namespace

bool AdcSupply::start() noexcept {
    adc_oneshot_unit_init_cfg_t setup{};
    setup.unit_id = unit;
    adc_oneshot_chan_cfg_t channel{};
    channel.atten = range;
    channel.bitwidth = ADC_BITWIDTH_DEFAULT;
    adc_cali_curve_fitting_config_t curve{};
    curve.unit_id = unit;
    curve.atten = range;
    curve.bitwidth = ADC_BITWIDTH_DEFAULT;
    return find(selected::battery::sense_adc, battery_) &&
           find(selected::battery::reference_adc, reference_) &&
           adc_oneshot_new_unit(&setup, &unit_) == ESP_OK &&
           adc_oneshot_config_channel(unit_, battery_, &channel) == ESP_OK &&
           adc_oneshot_config_channel(unit_, reference_, &channel) == ESP_OK &&
           adc_cali_create_scheme_curve_fitting(&curve, &calibration_) == ESP_OK;
}

bool AdcSupply::read(adc_channel_t channel, std::uint16_t &millivolts) noexcept {
    int value = 0;
    if (adc_oneshot_get_calibrated_result(unit_, calibration_, channel, &value) != ESP_OK ||
        value < 0) {
        return false;
    }
    millivolts = static_cast<std::uint16_t>(value);
    return true;
}

bool AdcSupply::read(power::Sample &sample) noexcept {
    return calibration_ != nullptr && read(battery_, sample.battery_mv) &&
           read(reference_, sample.reference_mv);
}

} // namespace mikrobi::board
