#ifndef MIKROBI_HOST_AUDIO_SDL_HPP
#define MIKROBI_HOST_AUDIO_SDL_HPP

#include "audio.hpp"

struct SDL_AudioStream;

namespace mikrobi::audio {
// The composition initializes SDL audio before open and owns its lifetime.
// A recording stream opens paused and runs only during an admitted generation.
class SdlMicrophone final : public Microphone {
  public:
    explicit SdlMicrophone(unsigned rate) noexcept : Microphone(rate) {}
    SdlMicrophone(const SdlMicrophone &) = delete;
    SdlMicrophone &operator=(const SdlMicrophone &) = delete;
    ~SdlMicrophone() override;
    void stop() noexcept override;

  private:
    bool open_device() noexcept override;
    bool resume() noexcept override;
    int available_bytes() noexcept override;
    int receive(Block &block, int bytes) noexcept override;
    SDL_AudioStream *stream_{};
};

class SdlSpeaker final : public Output {
  public:
    explicit SdlSpeaker(unsigned rate) noexcept : Output(rate, Pacing::device) {}
    SdlSpeaker(const SdlSpeaker &) = delete;
    SdlSpeaker &operator=(const SdlSpeaker &) = delete;
    ~SdlSpeaker() override;
    bool open() noexcept;
    bool write(const Block &block, unsigned frames) noexcept override;
    int queued(bool discard) noexcept override;
    bool flush() noexcept override;

  private:
    SDL_AudioStream *stream_{};
};
} // namespace mikrobi::audio
#endif
