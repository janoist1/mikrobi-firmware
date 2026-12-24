#include "nvs_records.hpp"

#include <esp_log.h>
#include <nvs_flash.h>

#include <array>
#include <cinttypes>
#include <cstdio>

#include "nvs_text.hpp"

namespace mikrobi::net {

using hal::Status;

namespace {
constexpr auto tag = "settings";
constexpr auto name_space = "mikrobi";
// Of 126 in each of the four pages. The two records and the namespace take 9 for good.
constexpr std::size_t spare_entries = 64;

struct Key {
    explicit Key(hal::RecordKey key) noexcept {
        std::snprintf(text.data(), text.size(), "%08" PRIx32, key.value);
    }
    std::array<char, NVS_KEY_NAME_MAX_SIZE> text{};
};

[[maybe_unused]] Status status_of(esp_err_t error) noexcept {
    switch (error) {
    case ESP_OK:
        return Status::ok;
    case ESP_ERR_NVS_NOT_ENOUGH_SPACE:
        return Status::no_space;
    default:
        return Status::io_error;
    }
}

[[maybe_unused]] esp_err_t put(const char *key, const std::uint8_t *input,
                               std::size_t size) noexcept {
    nvs_handle_t handle{};
    auto error = nvs_open(name_space, NVS_READWRITE, &handle);
    if (error != ESP_OK) {
        return error;
    }
    error = nvs_set_blob(handle, key, input, size); // A power loss leaves the old or the new one.
    if (error == ESP_OK) {
        error = nvs_commit(handle);
    }
    nvs_close(handle);
    return error;
}
} // namespace

Status NvsRecords::read(hal::RecordKey key, std::uint8_t *output, std::size_t capacity,
                        std::size_t &size) noexcept {
    NvsText store(name_space);
    return store.read_bytes(Key(key).text.data(), output, capacity, size);
}

Status NvsRecords::write(hal::RecordKey key, const std::uint8_t *input, std::size_t size) noexcept {
    if constexpr (keep_settings) {
        {
            const NvsText store(name_space);
            const auto opened = store.opened();
            if (opened != Status::ok && opened != Status::not_found) {
                return opened;
            }
            const auto room = store.free_entries();
            ESP_LOGI(tag, "%u entries free", static_cast<unsigned>(room));
            if (room < spare_entries) {
                return Status::no_space;
            }
        }
        auto error = nvs_flash_init(); // Never followed by an erase, whatever it says.
        if (error == ESP_OK) {
            error = put(Key(key).text.data(), input, size);
            nvs_flash_deinit();
        }
        return status_of(error);
    } else {
        static_cast<void>(key), static_cast<void>(input), static_cast<void>(size);
        return Status::unsupported;
    }
}

} // namespace mikrobi::net
