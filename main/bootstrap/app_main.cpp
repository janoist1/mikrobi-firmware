#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <new>

#include "board/esp_driver.hpp"
#include "board/jd9853_tuning.hpp"
#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gate_smoke.hpp"
#include "home_network.hpp"
#include "mikrobi/audio/driver/duplex.hpp"
#include "mikrobi/audio/history.hpp"
#include "mikrobi/audio/playout.hpp"
#include "mikrobi/board/bring_up.hpp"
#include "mikrobi/board/i2c_bus.hpp"
#include "mikrobi/board/selected.hpp"
#include "mikrobi/diagnostics/command.hpp"
#include "mikrobi/diagnostics/report.hpp"
#include "mikrobi/dsp/front_end.hpp"
#include "mikrobi/hal/types.hpp"
#include "mikrobi/net/built_server.hpp"
#include "mikrobi/opus/codec.hpp"
#include "mikrobi/resources/lease_owner.hpp"
#include "mikrobi/session/limits.hpp"
#include "mikrobi/session/turn.hpp"
#include "mikrobi/store/store.hpp"
#include "mikrobi/ui/boot.hpp"
#include "mikrobi/ui/eyes_display.hpp"
#include "mikrobi/ui/raster.hpp"
#include "mikrobi/wire/event.hpp"
#include "mikrobi/wire/streams.hpp"
#include "mikrobi/wss/client.hpp"
#include "native_diagnostics.hpp"
#include "t25s/robot.hpp"

namespace {
using namespace mikrobi;

// A volatile read happens at run time, so the linker has to keep what the entry reaches.
template <auto Entry> const volatile auto root = Entry;

template <auto... Entries> bool linked() noexcept { return (... && (root<Entries> != nullptr)); }

// A constructor has no address. The server is an argument, so the code behind it stays in the image
// of a build without one.
void make_network(void *place, const hal::MonotonicClock &clock, host::BufferPool &pool) {
    new (place) net::HomeNetwork(clock, pool, net::built_server);
}

// Nothing starts the robot before FW-015 does. These entry points keep it and every portable source
// in the image, which tools/build/t25s.py checks.
bool core_linked() noexcept {
    return linked<&gate_smoke::positive, &hal::duration_us>() &&
           linked<&audio::History::push, &audio::History::read, &audio::History::wake,
                  &audio::History::resume, &audio::History::playback, &audio::History::drain,
                  &audio::History::fence>() &&
           linked<&audio::Playout::begin, &audio::Playout::packet, &audio::Playout::end,
                  &audio::Playout::poll, &audio::Playout::report, &audio::Playout::cancel,
                  &audio::Playout::cancelled>() &&
           linked<&audio::driver::Duplex::start, &audio::driver::Duplex::poll,
                  &audio::driver::Duplex::read, &audio::driver::Duplex::write,
                  &audio::driver::Duplex::take, &audio::driver::Duplex::cancel>() &&
           linked<&diag::CommandLine::push, &diag::Journal::poll,
                  static_cast<void (*)(const diag::Output &, const diag::Journal &,
                                       std::uint32_t) noexcept>(&diag::report)>() &&
           linked<&board::I2cBus::transfer>() &&
           linked<static_cast<hal::Status (dsp::FrontEnd::*)(
                      hal::SamplePosition, const dsp::Capture24 &, dsp::Frame &) noexcept>(
                      &dsp::FrontEnd::process),
                  &dsp::FrontEnd::drop>() &&
           linked<&opus::Codec::open, &opus::Codec::upload, &opus::Codec::finish,
                  &opus::Codec::download, &opus::Codec::step, &opus::Codec::cancel>() &&
           linked<&resources::LeaseOwner::try_claim, &resources::LeaseOwner::stop,
                  &resources::LeaseOwner::release>() &&
           linked<&session::Turn::step, &session::Turn::next_deadline,
                  &session::Limits::expired>() &&
           linked<&store::Store::load, &store::Store::save, &store::Store::poll>() &&
           linked<&ui::BootDisplay::show, &ui::BootDisplay::poll, &ui::EyesDisplay::show,
                  &ui::EyesDisplay::poll>() &&
           linked<&wire::Codec::decode, &wire::Codec::encode, &wire::select, &wire::confirm,
                  &wire::Streams::open, &wire::Streams::packet, &wire::Streams::end>() &&
           linked<&wss::Client::start, &wss::Client::poll, &wss::Client::enqueue,
                  &wss::Client::abort, &wss::Client::stop>() &&
           linked<&net::HomeNetwork::start, &net::HomeNetwork::poll, &net::HomeNetwork::ready,
                  &make_network>() &&
           linked<&t25s::start, &t25s::stop>();
}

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

// Markers for the bench until FW-007 brings its schema. Numbers only.
void print_marker(const char *name, hal::MonotonicTime at) noexcept {
    std::printf("marker %s %" PRIu64 " us\n", name, at.us);
}
} // namespace

// The main task owns the board until FW-015 starts the robot. No camera, codec or network.
extern "C" void app_main() {
    if (!core_linked()) {
        std::abort();
    }
    diagnostics::start();
    static board::EspDriver driver{pixel_wire.size()};
    static board::Panel panel{
        driver, shape, board::jd9853_tuning, {pixel_wire.data(), pixel_wire.size()}};
    static board::BringUp bring_up{driver, panel};

    // Without a return from here a pixel transfer never ended. Rail and backlight are off then too.
    const auto outcome = bring_up.start({nullptr, paint}, {strips[0].data(), strips[0].size()});
    if (!outcome.ok()) {
        ESP_LOGE("board", "bring-up failed in step %u with status %u",
                 static_cast<unsigned>(outcome.step), static_cast<unsigned>(outcome.status));
        return; // Everything is undone, with rail and backlight off. The system idles.
    }
    print_marker("first_display", *bring_up.markers().first_display);
    for (bool pressed = false;; vTaskDelay(1)) {
        bring_up.poll_button();
        const auto &button = bring_up.markers().button;
        if (button && !pressed) {
            pressed = true;
            print_marker(button->held_at_boot ? "button_held_at_boot" : "button", button->at);
        }
    }
}
