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
           esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_event, this) ==
               ESP_OK &&
           esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, this) == ESP_OK &&
           esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, this) == ESP_OK &&
           esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK && esp_wifi_start() == ESP_OK &&
           // Sleep between beacons delays the reply audio. FW-023 decides about power.
           esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK;
}

bool WifiDriver::connect(const link::Network &network, std::uint32_t attempt) noexcept {
    wifi_config_t config{};
    std::memcpy(config.sta.ssid, network.ssid.data(), sizeof(config.sta.ssid));
    std::memcpy(config.sta.password, network.password.data(), sizeof(config.sta.password));
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    if (esp_wifi_set_config(WIFI_IF_STA, &config) != ESP_OK) {
        return false;
    }
    attempt_ = attempt;
    if (esp_wifi_connect() != ESP_OK) {
        attempt_ = 0;
        return false;
    }
    return true;
}

void WifiDriver::disconnect() noexcept { esp_wifi_disconnect(); }

bool WifiDriver::next(Event &event) noexcept {
    if (const auto attempt = overrun_.exchange(0); attempt != 0) {
        event = {Event::Kind::overrun, attempt, Loss::none};
        return true;
    }
    return xQueueReceive(events_, &event, 0) == pdTRUE;
}

std::uint32_t WifiDriver::entropy() noexcept { return esp_random(); }

void WifiDriver::on_event(void *self, esp_event_base_t base, std::int32_t id, void *data) {
    auto &driver = *static_cast<WifiDriver *>(self);
    if (base == WIFI_EVENT) {
        const auto &gone = *static_cast<const wifi_event_sta_disconnected_t *>(data);
        driver.report(Event::Kind::down, driver.attempt_.exchange(0), loss_of(gone.reason));
    } else {
        driver.report(id == IP_EVENT_STA_GOT_IP ? Event::Kind::address : Event::Kind::address_lost,
                      driver.attempt_);
    }
}

void WifiDriver::report(Event::Kind kind, std::uint32_t attempt, Loss loss) noexcept {
    const Event event{kind, attempt, loss};
    if (attempt != 0 && xQueueSend(events_, &event, 0) != pdTRUE) {
        overrun_ = attempt;
    }
}

} // namespace mikrobi::net
