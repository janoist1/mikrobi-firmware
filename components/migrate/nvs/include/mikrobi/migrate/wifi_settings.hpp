#ifndef MIKROBI_MIGRATE_WIFI_SETTINGS_HPP
#define MIKROBI_MIGRATE_WIFI_SETTINGS_HPP

#include <cstddef>
#include <cstdint>

#include "mikrobi/hal/types.hpp"
#include "mikrobi/link/link.hpp"

namespace mikrobi::migrate {

// The settings namespace in which the earlier firmware keeps its Wi-Fi networks.
inline constexpr char wifi_namespace[] = "wifi";

// Text entries of one stored namespace. On purpose there is no way to write.
class TextSource {
  public:
    virtual ~TextSource() = default;
    // Copies the text and its NUL. Status is ok, not_found, corrupt (larger than the
    // capacity, for example) or io_error. The output counts only on ok.
    virtual hal::Status read(const char *key, char *output, std::size_t capacity) noexcept = 0;
};

struct WifiImport {
    // ok with at least one network, not_found without any. Any other status is a failure of the
    // storage, and then no network is returned.
    hal::Status status = hal::Status::not_found;
    std::uint8_t skipped = 0; // Entries that cannot be used. Which ones is not reported.
};

// Reads the networks in the order of the earlier firmware, the preferred one first.
WifiImport read_wifi(TextSource &source, link::Networks &networks) noexcept;

} // namespace mikrobi::migrate

#endif
