#include "nvs_text.hpp"

#include <nvs_flash.h>

namespace mikrobi::net {

using hal::Status;

NvsText::NvsText(const char *name_space) noexcept : opened_(open(name_space)) {}

NvsText::~NvsText() {
    if (opened_ == Status::ok) {
        nvs_close(handle_);
    }
    if (started_) {
        nvs_flash_deinit_partition(partition_.label);
    }
}

Status NvsText::open(const char *name_space) noexcept {
    const auto *installed = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, NVS_DEFAULT_PART_NAME);
    if (installed == nullptr) {
        return Status::io_error;
    }
    // An open store would keep its own writable entry.
    nvs_stats_t stats{};
    if (nvs_get_stats(installed->label, &stats) != ESP_ERR_NVS_NOT_INITIALIZED) {
        return Status::busy;
    }
    partition_ = *installed;
    partition_.readonly = true;
    if (nvs_flash_init_partition_ptr(&partition_) != ESP_OK) {
        return Status::io_error;
    }
    started_ = true;
    switch (nvs_open_from_partition(partition_.label, name_space, NVS_READONLY, &handle_)) {
    case ESP_OK:
        return Status::ok;
    case ESP_ERR_NVS_NOT_FOUND:
        return Status::not_found;
    default:
        return Status::io_error;
    }
}

Status NvsText::read(const char *key, char *output, std::size_t capacity) noexcept {
    if (opened_ != Status::ok) {
        return opened_;
    }
    auto size = capacity;
    switch (nvs_get_str(handle_, key, output, &size)) {
    case ESP_OK:
        return Status::ok;
    case ESP_ERR_NVS_NOT_FOUND: // Also for an entry of another type.
        return Status::not_found;
    case ESP_ERR_NVS_INVALID_LENGTH:
        return Status::corrupt;
    default:
        return Status::io_error;
    }
}

Status NvsText::read_bytes(const char *key, std::uint8_t *output, std::size_t capacity,
                           std::size_t &size) noexcept {
    if (opened_ != Status::ok) {
        return opened_;
    }
    size = capacity;
    switch (nvs_get_blob(handle_, key, output, &size)) {
    case ESP_OK:
        return Status::ok;
    case ESP_ERR_NVS_NOT_FOUND:
        return Status::not_found;
    case ESP_ERR_NVS_INVALID_LENGTH:
        return Status::no_space;
    default:
        return Status::io_error;
    }
}

std::size_t NvsText::free_entries() const noexcept {
    nvs_stats_t stats{};
    return started_ && nvs_get_stats(partition_.label, &stats) == ESP_OK ? stats.available_entries
                                                                         : 0;
}

} // namespace mikrobi::net
