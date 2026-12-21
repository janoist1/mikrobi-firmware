#include "sdl_video.hpp"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_timer.h>

namespace mikrobi::desktop {

bool SdlVideo::open() noexcept {
    MIKROBI_REQUIRE(!initialized_);
    if (initialized_ || !SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        return false;
    }
    initialized_ = true;
    if (SDL_CreateWindowAndRenderer("Mikrobi", Frame::width, Frame::height, 0, &window_,
                                    &renderer_)) {
        texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING,
                                     Frame::width, Frame::height);
    }
    if (!texture_) {
        release();
        return false;
    }
    MIKROBI_ENSURE(window_ && renderer_ && texture_);
    return true;
}

bool SdlVideo::step(Desktop &desktop) noexcept {
    MIKROBI_REQUIRE(initialized_);
    return desktop.pump();
}

bool SdlVideo::poll_window(SDL_Event &input) noexcept {
    SDL_PumpEvents();
    // Unread keys stay queued. Pointer, text and drop input would fill SDL's bounded
    // queue behind them until SDL refuses the close event itself.
    SDL_FlushEvents(SDL_EVENT_TEXT_EDITING, SDL_EVENT_DROP_POSITION);
    for (auto type : {SDL_EVENT_QUIT, SDL_EVENT_WINDOW_CLOSE_REQUESTED, SDL_EVENT_WINDOW_EXPOSED}) {
        if (SDL_HasEvent(type)) {
            // A single close or redraw covers every pending event of the same type.
            SDL_FlushEvent(type);
            input.type = type;
            return true;
        }
    }
    return false;
}

bool SdlVideo::poll_event(SDL_Event &input, std::uint64_t &ticks_ns) noexcept {
    if (!SDL_PollEvent(&input)) {
        return false;
    }
    ticks_ns = SDL_GetTicksNS();
    return true;
}

bool SdlVideo::draw(const Frame &frame) noexcept {
    MIKROBI_REQUIRE(texture_ && renderer_);
    return SDL_UpdateTexture(texture_, nullptr, frame.pixels.data(), Frame::width * 2) &&
           SDL_RenderClear(renderer_) && SDL_RenderTexture(renderer_, texture_, nullptr, nullptr) &&
           SDL_RenderPresent(renderer_);
}

void SdlVideo::release() noexcept {
    if (texture_) {
        SDL_DestroyTexture(texture_);
        texture_ = nullptr;
    }
    if (renderer_) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    if (initialized_) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        initialized_ = false;
    }
    MIKROBI_ENSURE(!window_ && !renderer_ && !texture_ && !initialized_);
}

} // namespace mikrobi::desktop
