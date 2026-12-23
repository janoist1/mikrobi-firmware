#ifndef MIKROBI_MAIN_AUDIO_ESP_I2S_HPP
#define MIKROBI_MAIN_AUDIO_ESP_I2S_HPP

#include "mikrobi/audio/driver/duplex.hpp"
#include "mikrobi/board/selected.hpp"

#include "driver/i2s_common.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace mikrobi::audio::driver {

// Where the microphone is in a frame of the selected board. The profile check demands one.
constexpr unsigned microphone_slot() noexcept {
    unsigned slot = 0;
    while (board::selected::audio::input_slots[slot] != board::Slot::microphone) {
        ++slot;
    }
    return slot;
}

// The I2S port over ESP-IDF, for the selected board profile. One static object, because the
// interrupt reads it and it has to be in internal RAM. The audio task makes every call, and it is
// pinned to core 1: `open` puts the interrupt on the core that it runs on. `open` refuses another
// core, and an object or queues outside internal RAM, with `invalid`.
class EspI2s final : public I2s {
  public:
    hal::Status open(Notices &received, Notices &sent) noexcept override;
    void close() noexcept override;
    hal::Status start() noexcept override;
    void stop() noexcept override;
    void wait(std::uint32_t limit_us) noexcept override;
    hal::MonotonicTime now() const noexcept override;

  private:
    esp_err_t configure() noexcept;
    static bool on_received(i2s_chan_handle_t, i2s_event_data_t *event, void *self);
    static bool on_sent(i2s_chan_handle_t, i2s_event_data_t *event, void *self);

    i2s_chan_handle_t rx_{};
    i2s_chan_handle_t tx_{};
    Notices *received_{};
    Notices *sent_{};
    TaskHandle_t task_{};
};

} // namespace mikrobi::audio::driver

#endif
