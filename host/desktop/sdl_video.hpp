#ifndef MIKROBI_DESKTOP_SDL_VIDEO_HPP
#define MIKROBI_DESKTOP_SDL_VIDEO_HPP

#include "desktop.hpp"

struct SDL_Window;
struct SDL_Renderer;
struct SDL_Texture;

namespace mikrobi::desktop {

// Main thread only. Open before binding a Window. The caller must pace step until
// it returns false. It never waits for events. A failed draw closes the desktop.
// Own just the video subsystem reference. Composition owns process-wide SDL shutdown.
class SdlVideo final : public Video {
  public:
    SdlVideo() = default;
    SdlVideo(const SdlVideo &) = delete;
    SdlVideo &operator=(const SdlVideo &) = delete;
    ~SdlVideo() override { release(); }

    bool open(Size size) noexcept;
    bool step(Desktop &desktop) noexcept;
    bool poll_window(SDL_Event &input) noexcept override;
    bool poll_event(SDL_Event &input, std::uint64_t &ticks_ns) noexcept override;
    bool draw(const Frame &frame) noexcept override;
    void release() noexcept override;

  private:
    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
    SDL_Texture *texture_ = nullptr;
    bool initialized_ = false;
};

} // namespace mikrobi::desktop
#endif
