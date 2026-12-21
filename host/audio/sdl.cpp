#include "sdl.hpp"
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_hints.h>

namespace mikrobi::audio {

SdlMicrophone::~SdlMicrophone() {
    if (stream_) {
        SDL_DestroyAudioStream(stream_);
    }
}

bool SdlMicrophone::open_device() noexcept {
    if (stream_) {
        return false;
    }
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, static_cast<int>(rate())};
    // Bound SDL's recording backlog even if the owner stops polling. This callback
    // runs under SDL's stream lock and never touches a HAL slot or receiver.
    const auto limit = [](void *context, SDL_AudioStream *stream, int added, int total) {
        auto &mic = *static_cast<SdlMicrophone *>(context);
        if (mic.on_put(added, total)) {
            SDL_ClearAudioStream(stream);
        }
    };
    SDL_SetHintWithPriority(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512", SDL_HINT_DEFAULT);
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, limit, this);
    return stream_ != nullptr;
}

bool SdlMicrophone::resume() noexcept {
    return stream_ && SDL_ClearAudioStream(stream_) && SDL_ResumeAudioStreamDevice(stream_);
}

int SdlMicrophone::available_bytes() noexcept {
    return stream_ ? SDL_GetAudioStreamAvailable(stream_) : -1;
}

int SdlMicrophone::receive(Block &block, int bytes) noexcept {
    return SDL_GetAudioStreamData(stream_, block.data(), bytes);
}

void SdlMicrophone::stop() noexcept {
    if (stream_ && (!SDL_PauseAudioStreamDevice(stream_) || !SDL_ClearAudioStream(stream_))) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
}

SdlSpeaker::~SdlSpeaker() {
    if (stream_) {
        SDL_DestroyAudioStream(stream_);
    }
}

bool SdlSpeaker::open() noexcept {
    if (stream_ || !supported(rate_hz)) {
        return false;
    }
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, static_cast<int>(rate_hz)};
    const auto pull = [](void *context, SDL_AudioStream *, int additional, int) {
        static_cast<SdlSpeaker *>(context)->on_pull(additional);
    };
    SDL_SetHintWithPriority(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512", SDL_HINT_DEFAULT);
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, pull, this);
    if (!stream_) {
        return false;
    }
    SDL_AudioSpec actual{};
    int frames = 0;
    if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream_), &actual, &frames) ||
        !set_device_period(frames, actual.freq) || !SDL_ResumeAudioStreamDevice(stream_)) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
    return stream_ != nullptr;
}

bool SdlSpeaker::write(const Block &block, unsigned frames) noexcept {
    return stream_ && frames <= block.size() &&
           SDL_PutAudioStreamData(stream_, block.data(), static_cast<int>(frames * 2));
}

int SdlSpeaker::queued(bool discard) noexcept {
    if (!stream_ || !SDL_LockAudioStream(stream_)) {
        return -1;
    }
    const int bytes = SDL_GetAudioStreamQueued(stream_);
    const bool cleared = !discard || SDL_ClearAudioStream(stream_);
    SDL_UnlockAudioStream(stream_);
    if (!cleared) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
        return -1;
    }
    return bytes >= 0 ? bytes / 2 : -1;
}

bool SdlSpeaker::flush() noexcept { return stream_ && SDL_FlushAudioStream(stream_); }
} // namespace mikrobi::audio
