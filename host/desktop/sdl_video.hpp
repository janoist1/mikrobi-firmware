#ifndef MIKROBI_DESKTOP_SDL_VIDEO_HPP
#define MIKROBI_DESKTOP_SDL_VIDEO_HPP

#include "desktop.hpp"

struct SDL_Window;
struct SDL_Renderer;
struct SDL_Texture;

namespace mikrobi::desktop {

// Main thread only. Open before binding a Window. Call step on that thread until false.
// Own just the video subsystem reference. Composition owns process-wide SDL shutdown.
class SdlVideo final : public Video {
  public:
    SdlVideo() = default;
    SdlVideo(const SdlVideo &) = delete;
    SdlVideo &operator=(const SdlVideo &) = delete;
    ~SdlVideo() override { release(); }

    bool open() noexcept;
    bool step(Desktop &desktop) noexcept;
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
