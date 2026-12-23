#include "audio/esp_i2s.hpp"

#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"

namespace mikrobi::audio::driver {
using hal::Status;

namespace {
namespace board_audio = board::selected::audio;
static_assert(board_audio::codec == "es8388", "the codec driver is for this chip");
static_assert(board_audio::sample_rate_hz == sample_rate.hz);
static_assert(board_audio::input_slots.size() == frame_slots && microphone_slot() < frame_slots);

constexpr BaseType_t audio_core = 1;
constexpr std::uint32_t tick_us = 1'000'000 / configTICK_RATE_HZ;

constexpr gpio_num_t gpio(board::Pin number) { return static_cast<gpio_num_t>(number); }

Status status_of(esp_err_t error) {
    if (error == ESP_OK) {
        return Status::ok;
    }
    return error == ESP_ERR_NO_MEM ? Status::no_space : Status::io_error;
}

// Both run with the flash cache off, so they and all that they touch are in internal RAM.
[[gnu::always_inline]] inline bool notify(Notices &notices, const i2s_event_data_t &event,
                                          TaskHandle_t task) {
    notices.push({static_cast<std::int16_t *>(event.dma_buf),
                  static_cast<std::uint32_t>(event.size),
                  {static_cast<std::uint64_t>(esp_timer_get_time())}});
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(task, &woken);
    return woken == pdTRUE;
}
} // namespace

bool IRAM_ATTR EspI2s::on_received(i2s_chan_handle_t, i2s_event_data_t *event, void *self) {
    const auto *port = static_cast<EspI2s *>(self);
    return notify(*port->received_, *event, port->task_);
}

bool IRAM_ATTR EspI2s::on_sent(i2s_chan_handle_t, i2s_event_data_t *event, void *self) {
    const auto *port = static_cast<EspI2s *>(self);
    return notify(*port->sent_, *event, port->task_);
}

Status EspI2s::open(Notices &received, Notices &sent) noexcept {
    if (xPortGetCoreID() != audio_core) {
        return Status::invalid;
    }
    // The interrupt uses all three, also while the flash cache and the PSRAM are off.
    if (!esp_ptr_internal(this) || !esp_ptr_internal(&received) || !esp_ptr_internal(&sent)) {
        return Status::invalid;
    }
    received_ = &received;
    sent_ = &sent;
    task_ = xTaskGetCurrentTaskHandle();
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    channel.dma_desc_num = ring_blocks;
    channel.dma_frame_num = block_frames;
    channel.auto_clear_after_cb = true; // An empty ring sends silence.
    auto error = i2s_new_channel(&channel, &tx_, &rx_);
    if (error == ESP_OK) {
        error = configure();
        if (error != ESP_OK) {
            close();
        }
    }
    return status_of(error);
}

// The SDK takes descriptors and buffers from internal DMA memory here.
esp_err_t EspI2s::configure() noexcept {
    i2s_std_config_t config{};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate.hz); // Master clock 256 times.
    config.slot_cfg =
        I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    config.gpio_cfg.mclk = gpio(board_audio::mclk);
    config.gpio_cfg.bclk = gpio(board_audio::bclk);
    config.gpio_cfg.ws = gpio(board_audio::ws);
    config.gpio_cfg.dout = gpio(board_audio::dout);
    config.gpio_cfg.din = gpio(board_audio::din);

    i2s_event_callbacks_t receive{};
    receive.on_recv = on_received;
    i2s_event_callbacks_t send{};
    send.on_sent = on_sent;
    auto error = i2s_channel_init_std_mode(tx_, &config);
    if (error == ESP_OK) {
        error = i2s_channel_init_std_mode(rx_, &config);
    }
    if (error == ESP_OK) {
        error = i2s_channel_register_event_callback(tx_, &send, this);
    }
    if (error == ESP_OK) {
        error = i2s_channel_register_event_callback(rx_, &receive, this);
    }
    return error;
}

void EspI2s::close() noexcept {
    i2s_del_channel(rx_);
    i2s_del_channel(tx_);
    rx_ = nullptr;
    tx_ = nullptr;
}

Status EspI2s::start() noexcept {
    auto error = i2s_channel_enable(tx_);
    if (error == ESP_OK) {
        error = i2s_channel_enable(rx_);
        if (error != ESP_OK) {
            i2s_channel_disable(tx_);
        }
    }
    return status_of(error);
}

void EspI2s::stop() noexcept {
    i2s_channel_disable(rx_);
    i2s_channel_disable(tx_);
}

void EspI2s::wait(std::uint32_t limit_us) noexcept {
    ulTaskNotifyTake(pdTRUE, limit_us / tick_us + 1); // The first tick may come at once.
}

hal::MonotonicTime EspI2s::now() const noexcept {
    return {static_cast<std::uint64_t>(esp_timer_get_time())};
}

} // namespace mikrobi::audio::driver
