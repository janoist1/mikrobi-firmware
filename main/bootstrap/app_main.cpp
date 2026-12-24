#include <array>
#include <cstdint>

#include "board/esp_driver.hpp"
#include "board/jd9853_tuning.hpp"
#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mikrobi/board/bring_up.hpp"
#include "mikrobi/board/selected.hpp"
#include "mikrobi/ui/boot.hpp"
#include "mikrobi/ui/raster.hpp"
#include "mikrobi/ui/scene.hpp"
#include "startup/esp_machine.hpp"

namespace {
using namespace mikrobi;

// The eyes follow the panel of the selected board, which has to suit them.
namespace display = board::selected::display;
constexpr ui::Geometry image{display::width, display::height};
static_assert(ui::supported(image));
static_assert(display::controller == "jd9853", "the panel driver is for this controller");

constexpr board::PanelShape shape{display::native_width, display::native_height, display::swap_xy,
                                  display::mirror_x, display::mirror_y};

// Both in internal RAM. The strips belong to the robot after the bring-up.
DMA_ATTR std::array<std::uint8_t, 4096> pixel_wire;
ui::StripPool strips;

// There is no network yet, and the picture says so.
void paint(void *, std::uint16_t *pixels, std::uint16_t y, std::uint16_t rows) noexcept {
    ui::draw({pixels, image.width, y, rows}, image, ui::Face::offline);
}

void log(const startup::Startup &start) noexcept {
    const auto board = start.board();
    ESP_LOGI("startup", "state %u, healthy %u", static_cast<unsigned>(start.state()),
             start.healthy() ? 1U : 0U);
    if (start.state() != startup::State::running) {
        ESP_LOGE("startup", "not running: state %u, reset %u, board step %u with status %u",
                 static_cast<unsigned>(start.state()), static_cast<unsigned>(start.reset()),
                 static_cast<unsigned>(board.step), static_cast<unsigned>(board.status));
    }
}
} // namespace

// The main task owns the board until the robot takes it over, and then only watches. All order and
// every failure is in startup::Startup.
extern "C" void app_main() {
    static board::EspDriver driver{pixel_wire.size()};
    static board::Panel panel{
        driver, shape, board::jd9853_tuning, {pixel_wire.data(), pixel_wire.size()}};
    static board::BringUp bring_up{driver, panel};
    static startup::EspMachine machine{{driver, bring_up, panel, strips}};
    static startup::Startup start{driver, bring_up, panel, strips, machine};

    // Without a return from here a pixel transfer never ended. Rail and backlight are off then too.
    start.run({nullptr, paint});
    log(start);
    for (bool healthy = false; start.poll(); vTaskDelay(pdMS_TO_TICKS(100))) {
        if (healthy != start.healthy()) {
            healthy = start.healthy();
            log(start);
        }
    }
    // Nothing runs any more, and the system idles. The USB port keeps working.
}
