#ifndef MIKROBI_NET_NVS_TEXT_HPP
#define MIKROBI_NET_NVS_TEXT_HPP

#include <esp_partition.h>
#include <nvs.h>

#include "mikrobi/migrate/wifi_settings.hpp"

namespace mikrobi::net {

// One namespace of the settings partition that the earlier firmware uses. The SDK repairs and
// erases pages even while it opens NVS for reading. So this opens a copy of the partition entry
// that is marked read-only, and the SDK then refuses every write and erase below NVS. A store that
// cannot be opened without a repair stays as it is. The SDK also skips its checks for duplicate
// entries and interrupted page moves, so after a power loss a value can be an older one.
//
// Use it before anything else opens NVS. The destructor closes NVS again.
class NvsText final : public migrate::TextSource {
  public:
    explicit NvsText(const char *name_space) noexcept;
    ~NvsText() override;
    NvsText(const NvsText &) = delete;
    NvsText &operator=(const NvsText &) = delete;

    // not_found if there never was such a namespace, busy if NVS is already open, else io_error.
    hal::Status opened() const noexcept { return opened_; }
    hal::Status read(const char *key, char *output, std::size_t capacity) noexcept override;
    // A blob. no_space if it is larger than the capacity.
    hal::Status read_bytes(const char *key, std::uint8_t *output, std::size_t capacity,
                           std::size_t &size) noexcept;
    // Of the whole partition, without the page that NVS keeps for itself. Zero if it is not open.
    std::size_t free_entries() const noexcept;

  private:
    hal::Status open(const char *name_space) noexcept;

    esp_partition_t partition_{};
    bool started_ = false;
    nvs_handle_t handle_ = 0;
    hal::Status opened_;
};

} // namespace mikrobi::net

#endif
