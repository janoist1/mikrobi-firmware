#include "board/esp_driver.hpp"

#include "mikrobi/board/selected.hpp"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/task.h"

namespace mikrobi::board {
using hal::Status;

namespace {
// Controllers of the chip that this adapter takes. They are its own choice, not board facts.
constexpr auto lcd_host = SPI3_HOST;
constexpr auto light_mode = LEDC_LOW_SPEED_MODE;
constexpr auto light_timer = LEDC_TIMER_0;
constexpr auto light_channel = LEDC_CHANNEL_0;
constexpr auto light_resolution = LEDC_TIMER_10_BIT;
constexpr std::uint32_t light_full = 1U << 10;
constexpr std::uint32_t tick_us = 1'000'000 / configTICK_RATE_HZ;

// The ticks that last at least this long. The first one may come at once.
constexpr TickType_t ticks(std::uint32_t us) {
    return us == 0 ? 0 : us / tick_us + (us % tick_us != 0 ? 1 : 0) + 1;
}

constexpr gpio_num_t gpio(Pin number) { return static_cast<gpio_num_t>(number); }

Status status_of(esp_err_t error) {
    switch (error) {
    case ESP_OK:
        return Status::ok;
    case ESP_ERR_TIMEOUT:
        return Status::timed_out;
    case ESP_ERR_NO_MEM:
        return Status::no_space;
    default:
        return Status::io_error;
    }
}
} // namespace

EspDriver::EspDriver(std::size_t max_send) noexcept
    : max_send_(max_send), i2c_lock_(xSemaphoreCreateMutexStatic(&i2c_storage_)) {}

Status EspDriver::set_rail(bool on) noexcept {
    const auto number = gpio(selected::rail::pin);
    // The level first, so that the pin never drives the wrong one.
    auto error = gpio_set_level(number, on != selected::rail::active_low ? 1 : 0);
    if (error == ESP_OK && !rail_claimed_) {
        gpio_config_t config{};
        config.pin_bit_mask = 1ULL << number;
        config.mode = GPIO_MODE_OUTPUT;
        error = gpio_config(&config);
        rail_claimed_ = error == ESP_OK;
    }
    return status_of(error);
}

Status EspDriver::set_backlight(std::uint8_t percent) noexcept {
    const auto duty = light_full * (percent < 100U ? percent : 100U) / 100U;
    if (light_claimed_) {
        auto error = ledc_set_duty(light_mode, light_channel, duty);
        if (error == ESP_OK) {
            error = ledc_update_duty(light_mode, light_channel);
        }
        return status_of(error);
    }
    ledc_timer_config_t timer{};
    timer.speed_mode = light_mode;
    timer.duty_resolution = light_resolution;
    timer.timer_num = light_timer;
    timer.freq_hz = selected::backlight::pwm_hz;
    timer.clk_cfg = LEDC_AUTO_CLK;
    auto error = ledc_timer_config(&timer);
    if (error == ESP_OK) {
        ledc_channel_config_t channel{};
        channel.gpio_num = gpio(selected::backlight::pin);
        channel.speed_mode = light_mode;
        channel.channel = light_channel;
        channel.timer_sel = light_timer;
        channel.duty = duty;
        channel.flags.output_invert = selected::backlight::active_low ? 1 : 0;
        error = ledc_channel_config(&channel);
    }
    light_claimed_ = error == ESP_OK;
    return status_of(error);
}

Status EspDriver::open(Part part) noexcept {
    switch (part) {
    case Part::button:
        return status_of(open_button());
    case Part::i2c:
        return status_of(open_i2c());
    case Part::panel:
        return status_of(open_panel());
    }
    return Status::invalid;
}

void EspDriver::close(Part part) noexcept {
    switch (part) {
    case Part::button:
        gpio_reset_pin(gpio(selected::button::pin));
        break;
    case Part::i2c:
        i2c_master_bus_rm_device(device_);
        i2c_del_master_bus(bus_);
        float_i2c();
        device_ = nullptr;
        bus_ = nullptr;
        break;
    case Part::panel:
        esp_lcd_panel_io_del(panel_); // Waits for a transfer that is still on its way.
        spi_bus_free(lcd_host);
        panel_ = nullptr;
        sending_.store(false, std::memory_order_release);
        break;
    }
}

// Only ever an input. The pin selects the boot mode when the chip leaves reset.
esp_err_t EspDriver::open_button() noexcept {
    gpio_config_t config{};
    config.pin_bit_mask = 1ULL << gpio(selected::button::pin);
    config.mode = GPIO_MODE_INPUT;
    config.pull_up_en = selected::button::active_low ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    config.pull_down_en =
        selected::button::active_low ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE;
    return gpio_config(&config);
}

bool EspDriver::button_down() noexcept {
    return (gpio_get_level(gpio(selected::button::pin)) != 0) != selected::button::active_low;
}

esp_err_t EspDriver::open_panel() noexcept {
    spi_bus_config_t bus{};
    bus.sclk_io_num = gpio(selected::display::sclk);
    bus.mosi_io_num = gpio(selected::display::mosi);
    bus.miso_io_num = GPIO_NUM_NC;
    bus.quadwp_io_num = GPIO_NUM_NC;
    bus.quadhd_io_num = GPIO_NUM_NC;
    bus.data4_io_num = GPIO_NUM_NC;
    bus.data5_io_num = GPIO_NUM_NC;
    bus.data6_io_num = GPIO_NUM_NC;
    bus.data7_io_num = GPIO_NUM_NC;
    bus.max_transfer_sz = static_cast<int>(max_send_);
    auto error = spi_bus_initialize(lcd_host, &bus, SPI_DMA_CH_AUTO);
    if (error != ESP_OK) {
        return error;
    }
    esp_lcd_panel_io_spi_config_t config{};
    config.cs_gpio_num = gpio(selected::display::cs);
    config.dc_gpio_num = gpio(selected::display::dc);
    config.pclk_hz = selected::display::clock_hz;
    config.trans_queue_depth = 1;
    config.on_color_trans_done = sent;
    config.user_ctx = this;
    config.lcd_cmd_bits = 8;
    config.lcd_param_bits = 8;
    error = esp_lcd_new_panel_io_spi(lcd_host, &config, &panel_);
    if (error != ESP_OK) {
        spi_bus_free(lcd_host);
    }
    return error;
}

Status EspDriver::command(std::uint8_t code, const std::uint8_t *data, std::size_t bytes) noexcept {
    return status_of(esp_lcd_panel_io_tx_param(panel_, code, data, bytes));
}

Status EspDriver::send(std::uint8_t code, const std::uint8_t *pixels, std::size_t bytes) noexcept {
    if (bytes == 0 || bytes > max_send_) {
        return Status::invalid;
    }
    sending_.store(true, std::memory_order_release);
    const auto error = esp_lcd_panel_io_tx_color(panel_, code, pixels, bytes);
    if (error != ESP_OK) { // Nothing was queued, so nobody else clears the flag.
        sending_.store(false, std::memory_order_release);
    }
    return status_of(error);
}

// In the interrupt of the SPI driver.
bool EspDriver::sent(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t *, void *self) {
    static_cast<EspDriver *>(self)->sending_.store(false, std::memory_order_release);
    return false;
}

// The SDK leaves its pull-ups on. They would feed codec and camera while the rail is off.
void EspDriver::float_i2c() noexcept {
    gpio_set_pull_mode(gpio(selected::i2c::sda), GPIO_FLOATING);
    gpio_set_pull_mode(gpio(selected::i2c::scl), GPIO_FLOATING);
}

esp_err_t EspDriver::open_i2c() noexcept {
    i2c_master_bus_config_t config{};
    config.i2c_port = I2C_NUM_0;
    config.sda_io_num = gpio(selected::i2c::sda);
    config.scl_io_num = gpio(selected::i2c::scl);
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7; // The typical value of the SDK.
    config.flags.enable_internal_pullup = selected::i2c::internal_pullups ? 1 : 0;
    auto error = i2c_new_master_bus(&config, &bus_);
    if (error != ESP_OK) {
        float_i2c();
        return error;
    }
    // One handle for all devices. Each transfer sets its address, under the lock.
    i2c_device_config_t device{};
    device.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    device.device_address = selected::audio::i2c_address;
    device.scl_speed_hz = selected::i2c::clock_hz;
    error = i2c_master_bus_add_device(bus_, &device, &device_);
    if (error != ESP_OK) {
        i2c_del_master_bus(bus_);
        float_i2c();
        bus_ = nullptr;
    }
    return error;
}

bool EspDriver::lock_i2c(std::uint32_t timeout_us) noexcept {
    return xSemaphoreTake(i2c_lock_, ticks(timeout_us)) == pdTRUE;
}

void EspDriver::unlock_i2c() noexcept { xSemaphoreGive(i2c_lock_); }

Status EspDriver::transfer_i2c(std::uint8_t address, const std::uint8_t *out, std::size_t out_bytes,
                               std::uint8_t *in, std::size_t in_bytes,
                               std::uint32_t timeout_us) noexcept {
    if (device_ == nullptr) {
        return Status::unavailable;
    }
    // The SDK applies this limit to each of its waits.
    const auto limit_ms = static_cast<int>(pdTICKS_TO_MS(ticks(timeout_us)));
    auto error = i2c_master_device_change_address(device_, address, limit_ms);
    if (error == ESP_OK) {
        if (in_bytes == 0) {
            error = i2c_master_transmit(device_, out, out_bytes, limit_ms);
        } else if (out_bytes == 0) {
            error = i2c_master_receive(device_, in, in_bytes, limit_ms);
        } else {
            error = i2c_master_transmit_receive(device_, out, out_bytes, in, in_bytes, limit_ms);
        }
    }
    return status_of(error);
}

hal::MonotonicTime EspDriver::now() noexcept {
    return {static_cast<std::uint64_t>(esp_timer_get_time())};
}

// Shorter than a tick keeps the CPU. Only the bring-up waits that short.
void EspDriver::wait_us(std::uint32_t us) noexcept {
    if (us < tick_us) {
        esp_rom_delay_us(us);
    } else {
        vTaskDelay(ticks(us));
    }
}

} // namespace mikrobi::board
