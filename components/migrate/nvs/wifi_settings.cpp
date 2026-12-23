#include "mikrobi/migrate/wifi_settings.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace mikrobi::migrate {

using hal::Status;

namespace {

// "ssid", "ssid1" to "ssid9", and the same for "password".
using Key = std::array<char, 12>;
static_assert(std::tuple_size_v<decltype(link::Networks::items)> == 10);

Key key_of(const char *name, std::size_t index) noexcept {
    Key key{};
    const auto length = std::strlen(name);
    std::copy_n(name, length, key.begin());
    if (index > 0) {
        key[length] = static_cast<char>('0' + index);
    }
    return key;
}

template <std::size_t Size>
Status read_text(TextSource &source, const char *name, std::size_t index,
                 std::array<char, Size> &text) noexcept {
    const auto status = source.read(key_of(name, index).data(), text.data(), text.size());
    const bool ended = std::find(text.begin(), text.end(), '\0') != text.end();
    return status == Status::ok && !ended ? Status::corrupt : status;
}

// WPA takes 8 to 63 characters, or a key of 64 hexadecimal digits.
bool usable(const link::Network &network) noexcept {
    const auto *password = network.password.data();
    const auto length = std::strlen(password);
    const bool key = length == 64 && std::all_of(password, password + length, [](unsigned char c) {
                         return std::isxdigit(c) != 0;
                     });
    return network.ssid[0] != '\0' && (length == 0 || (length >= 8 && length < 64) || key);
}

} // namespace

WifiImport read_wifi(TextSource &source, link::Networks &networks) noexcept {
    networks = {};
    WifiImport result;
    for (std::size_t index = 0; index < networks.items.size(); ++index) {
        link::Network network;
        auto status = read_text(source, "ssid", index, network.ssid);
        if (status == Status::not_found) {
            continue; // The earlier firmware also looks past a gap.
        }
        if (status == Status::ok) {
            status = read_text(source, "password", index, network.password);
        }
        if (status == Status::ok && usable(network)) {
            networks.items[networks.size++] = network;
        } else if (status == Status::ok || status == Status::not_found ||
                   status == Status::corrupt) {
            ++result.skipped;
        } else {
            networks = {};
            result.status = status;
            return result;
        }
    }
    result.status = networks.size > 0 ? Status::ok : Status::not_found;
    return result;
}

} // namespace mikrobi::migrate
