#include "wifi_driver.hpp"

#include <esp_log.h>
#include <esp_netif.h>
#include <esp_random.h>
#include <esp_wifi.h>
#include <esp_wifi_default.h>

#include <algorithm>
#include <cstring>

namespace mikrobi::net {

using link::Event;
using link::Loss;

namespace {

Loss loss_of(std::uint8_t reason) noexcept {
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return Loss::not_found;
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return Loss::refused;
    default:
        return Loss::lost;
    }
}

bool start_radio() noexcept {
    return esp_wifi_start() == ESP_OK &&
           // Sleep between beacons delays the reply audio. FW-023 decides about power.
           esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK;
}

} // namespace

bool WifiDriver::start() noexcept {
    // At their usual level these print the network name and the addresses.
    for (const auto *tag : {"wifi", "wpa", "net80211", "pp", "esp_netif_handlers"}) {
        esp_log_level_set(tag, ESP_LOG_ERROR);
    }
    events_ = xQueueCreateStatic(storage_.size() / sizeof(Event), sizeof(Event), storage_.data(),
                                 &control_);
    const auto loop = esp_event_loop_create_default();
    if (events_ == nullptr || esp_netif_init() != ESP_OK ||
        (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) ||
        esp_netif_create_default_wifi_sta() == nullptr) {
        return false;
    }
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    config.nvs_enable = 0; // The driver would keep its own settings in the old store.
    return esp_wifi_init(&config) == ESP_OK && esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
           esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, on_event, this) ==
               ESP_OK &&
           esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_STOP, on_event, this) == ESP_OK &&
           esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_event, this) ==
               ESP_OK &&
           esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, this) == ESP_OK &&
           esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, this) == ESP_OK &&
           esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK && start_radio();
}

bool WifiDriver::connect(const link::Network &network) noexcept {
    wifi_config_t config{};
    std::memcpy(config.sta.ssid, network.ssid.data(), sizeof(config.sta.ssid));
    std::memcpy(config.sta.password, network.password.data(), sizeof(config.sta.password));
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    return esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK && esp_wifi_connect() == ESP_OK;
}

// A failure shows as a missing stopped event or as the next failed connect.
void WifiDriver::restart() noexcept {
    esp_wifi_stop();
    start_radio();
}

bool WifiDriver::next(Event &event) noexcept {
    if (events_ == nullptr) {
        return false; // The start failed or never came. The owner still polls.
    }
    if (overrun_.exchange(false)) {
        event = {Event::Kind::overrun, Loss::none};
        return true;
    }
    return xQueueReceive(events_, &event, 0) == pdTRUE;
}

std::uint32_t WifiDriver::entropy() noexcept { return esp_random(); }

void WifiDriver::on_event(void *self, esp_event_base_t base, std::int32_t id, void *data) {
    auto &driver = *static_cast<WifiDriver *>(self);
    if (base == IP_EVENT) {
        driver.report(id == IP_EVENT_STA_GOT_IP ? Event::Kind::address : Event::Kind::address_lost);
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        driver.report(Event::Kind::down,
                      loss_of(static_cast<const wifi_event_sta_disconnected_t *>(data)->reason));
    } else {
        driver.report(id == WIFI_EVENT_STA_CONNECTED ? Event::Kind::associated
                                                     : Event::Kind::stopped);
    }
}

void WifiDriver::report(Event::Kind kind, Loss loss) noexcept {
    const Event event{kind, loss};
    if (xQueueSend(events_, &event, 0) != pdTRUE) {
        overrun_ = true;
    }
}

} // namespace mikrobi::net
