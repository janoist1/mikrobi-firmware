#ifndef MIKROBI_NET_WIFI_DRIVER_HPP
#define MIKROBI_NET_WIFI_DRIVER_HPP

#include <esp_event.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include <array>
#include <atomic>

#include "mikrobi/link/link.hpp"

namespace mikrobi::net {

// The station of the ESP32. The SDK reports from its event task, which only fills a queue. The
// SDK stores nothing in flash and never reconnects. Keep the object in internal RAM, because of
// the atomics, and for the whole life of the program.
class WifiDriver final : public link::Driver {
  public:
    WifiDriver() = default;
    WifiDriver(const WifiDriver &) = delete;
    WifiDriver &operator=(const WifiDriver &) = delete;

    // Once, before the link starts. Takes a while: the radio is calibrated on every start.
    bool start() noexcept;

    bool connect(const link::Network &network, std::uint32_t attempt) noexcept override;
    void disconnect() noexcept override;
    bool next(link::Event &event) noexcept override;
    std::uint32_t entropy() noexcept override;

  private:
    static void on_event(void *self, esp_event_base_t base, std::int32_t id, void *data);
    void report(link::Event::Kind kind, std::uint32_t attempt,
                link::Loss loss = link::Loss::none) noexcept;

    std::atomic<std::uint32_t> attempt_{0}; // Zero without one, so late events are dropped.
    std::atomic<std::uint32_t> overrun_{0}; // The attempt that lost an event.
    std::array<std::uint8_t, 8 * sizeof(link::Event)> storage_{};
    StaticQueue_t control_{};
    QueueHandle_t events_ = nullptr;
};

} // namespace mikrobi::net

#endif
