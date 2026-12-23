#ifndef MIKROBI_MAIN_BOARD_ESP_DRIVER_HPP
#define MIKROBI_MAIN_BOARD_ESP_DRIVER_HPP

#include "mikrobi/board/driver.hpp"

#include <atomic>

#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace mikrobi::board {

// The driver interface over ESP-IDF, for the selected board profile. One static object, because
// the atomic flag must be in internal RAM.
class EspDriver final : public Driver {
  public:
    // The largest number of pixel bytes in one `send`.
    explicit EspDriver(std::size_t max_send) noexcept;

    hal::Status set_rail(bool on) noexcept override;
    hal::Status set_backlight(std::uint8_t percent) noexcept override;
    hal::Status open(Part part) noexcept override;
    void close(Part part) noexcept override;
    bool button_down() noexcept override;
    hal::Status command(std::uint8_t code, const std::uint8_t *data,
                        std::size_t bytes) noexcept override;
    hal::Status send(std::uint8_t code, const std::uint8_t *pixels,
                     std::size_t bytes) noexcept override;
    bool sending() noexcept override { return sending_.load(std::memory_order_acquire); }
    bool lock_i2c(std::uint32_t timeout_us) noexcept override;
    void unlock_i2c() noexcept override;
    hal::Status transfer_i2c(std::uint8_t address, const std::uint8_t *out, std::size_t out_bytes,
                             std::uint8_t *in, std::size_t in_bytes,
                             std::uint32_t timeout_us) noexcept override;
    hal::MonotonicTime now() noexcept override;
    void wait_us(std::uint32_t us) noexcept override;

  private:
    esp_err_t open_button() noexcept;
    esp_err_t open_i2c() noexcept;
    static void float_i2c() noexcept;
    esp_err_t open_panel() noexcept;
    static bool sent(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t *, void *self);

    const std::size_t max_send_;
    std::atomic<bool> sending_{};
    bool rail_claimed_{};
    bool light_claimed_{};
    esp_lcd_panel_io_handle_t panel_{};
    i2c_master_bus_handle_t bus_{};
    i2c_master_dev_handle_t device_{};
    StaticSemaphore_t i2c_storage_{};
    SemaphoreHandle_t i2c_lock_{};
};

} // namespace mikrobi::board

#endif
