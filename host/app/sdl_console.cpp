#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>

#include <algorithm>
#include <cstdio>
#include <utility>

#include "audio/sdl.hpp"
#include "console.hpp"
#include "desktop.hpp"
#include "eyes_face.hpp"
#include "mikrobi/board/selected.hpp"
#include "sdl_video.hpp"

namespace mikrobi::app {
namespace {
constexpr unsigned device_rate = 48000;
namespace panel = board::selected::display;
constexpr desktop::Size panel_size{panel::width, panel::height};

// Takes the keys that no robot has a switch for. Every other event reaches the desktop unchanged.
class KeyedVideo final : public desktop::Video {
  public:
    bool open() noexcept { return screen_.open(panel_size); }
    bool poll_window(SDL_Event &input) noexcept override { return screen_.poll_window(input); }
    bool poll_event(SDL_Event &input, std::uint64_t &ticks_ns) noexcept override {
        while (screen_.poll_event(input, ticks_ns)) {
            if (input.type != SDL_EVENT_KEY_DOWN || !command(input.key.scancode)) {
                return true;
            }
            if (!input.key.repeat) {
                pressed_ = input.key.scancode;
            }
        }
        return false;
    }
    bool draw(const desktop::Frame &frame) noexcept override { return screen_.draw(frame); }
    void release() noexcept override { screen_.release(); }

    SDL_Scancode take() noexcept { return std::exchange(pressed_, SDL_SCANCODE_UNKNOWN); }

  private:
    static bool command(SDL_Scancode code) noexcept {
        return code == SDL_SCANCODE_W || code == SDL_SCANCODE_G || code == SDL_SCANCODE_C ||
               code == SDL_SCANCODE_Q;
    }
    desktop::SdlVideo screen_;
    SDL_Scancode pressed_ = SDL_SCANCODE_UNKNOWN;
};

class SdlConsole final : public Console {
  public:
    explicit SdlConsole(const hal::MonotonicClock &clock) : clock_(clock) {}
    ~SdlConsole() override {
        microphone_.reset();
        speaker_.reset();
        if (audio_) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    }

    bool open(const Options &options) override;
    audio::Input *input() noexcept override { return microphone_.get(); }
    audio::Output *output() noexcept override { return speaker_.get(); }
    Face *face() noexcept override { return face_.get(); }
    void step(Robot &robot) noexcept override;
    bool close() noexcept override;

  private:
    void open_window(std::uint32_t seed);
    void read_button() noexcept;
    void keys(Robot &robot) noexcept;

    const hal::MonotonicClock &clock_;
    bool audio_ = false;
    std::unique_ptr<audio::SdlMicrophone> microphone_;
    std::unique_ptr<audio::SdlSpeaker> speaker_;

    ui::StripPool pixels_{};
    KeyedVideo video_;
    std::unique_ptr<desktop::Window> window_;
    std::unique_ptr<desktop::Desktop> desktop_;
    std::unique_ptr<EyesFace> face_;
    std::uint64_t reads_ = 0;
    bool reading_ = false;
    bool pressed_ = false;
    bool closed_ = false;
};

bool SdlConsole::open(const Options &options) {
    if (options.microphone || options.speaker) {
        audio_ = SDL_InitSubSystem(SDL_INIT_AUDIO);
        if (!audio_) {
            return false;
        }
    }
    if (options.microphone) {
        microphone_ = std::make_unique<audio::SdlMicrophone>(device_rate);
        if (microphone_->open(audio::MicToken::enable) != hal::Status::ok) {
            return false;
        }
    }
    if (options.speaker) {
        speaker_ = std::make_unique<audio::SdlSpeaker>(device_rate);
        if (!speaker_->open()) {
            return false;
        }
    }
    if (options.window) {
        if (!video_.open()) {
            return false;
        }
        open_window(options.seed.value_or(1));
    }
    return true;
}

void SdlConsole::open_window(std::uint32_t seed) {
    window_ = std::make_unique<desktop::Window>(video_, panel_size);
    const desktop::PixelPool pool{reinterpret_cast<const std::byte *>(pixels_.data()),
                                  EyesFace::pool_id, std::tuple_size_v<ui::StripPool>,
                                  sizeof(ui::StripSlot)};
    desktop_ = std::make_unique<desktop::Desktop>(clock_, pool, panel_size, window_.get());
    face_ = std::make_unique<EyesFace>(desktop_->screen, clock_, pixels_,
                                       ui::Geometry{panel::width, panel::height}, seed);
    std::fputs("keys: space talk/stop/interrupt, w wake, g greeting, c cancel, q quit\n", stderr);
}

void SdlConsole::read_button() noexcept {
    if (reading_) {
        return;
    }
    reading_ = true;
    const hal::Receiver<hal::ButtonEvent> done{
        this, [](void *self, const hal::ButtonEvent &event) noexcept {
            auto &console = *static_cast<SdlConsole *>(self);
            console.reading_ = false;
            console.pressed_ = event.result.status == hal::Status::ok &&
                               event.button == hal::Button::primary &&
                               event.edge == hal::ButtonEdge::pressed;
        }};
    reading_ = desktop_->buttons.next({{{1}, ++reads_}, {{UINT64_MAX}}}, done) == hal::Status::ok;
}

void SdlConsole::keys(Robot &robot) noexcept {
    if (std::exchange(pressed_, false)) {
        robot.link().talk();
    }
    switch (video_.take()) {
    case SDL_SCANCODE_W:
        robot.link().wake(session::Detector::button, false);
        break;
    case SDL_SCANCODE_G:
        robot.link().wake(session::Detector::button, true);
        break;
    case SDL_SCANCODE_C:
        robot.link().cancel();
        break;
    case SDL_SCANCODE_Q:
        robot.quit();
        break;
    default:
        break;
    }
}

void SdlConsole::step(Robot &robot) noexcept {
    if (!desktop_ || closed_) {
        return;
    }
    read_button();
    const bool shown = desktop_->pump();
    closed_ = desktop_->poll();
    keys(robot);
    if (!shown) {
        robot.quit();
    }
}

bool SdlConsole::close() noexcept {
    if (!desktop_ || closed_) {
        return true;
    }
    desktop_->request_close();
    desktop_->pump();
    closed_ = desktop_->poll();
    return closed_;
}
} // namespace

std::unique_ptr<Console> make_console(const hal::MonotonicClock &clock) {
    return std::make_unique<SdlConsole>(clock);
}

} // namespace mikrobi::app
