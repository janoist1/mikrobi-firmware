#ifndef MIKROBI_HOST_APP_TRACK_HPP
#define MIKROBI_HOST_APP_TRACK_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "audio/audio.hpp"

namespace mikrobi::app {

using Clip = std::vector<std::int16_t>; // Mono, 16 kHz.

// Decode a synthetic 16 kHz WAV file. Empty for anything else.
Clip load_clip(const std::vector<std::uint8_t> &file);

// A microphone in a silent room. It delivers silence forever and mixes in nothing: a clip replaces
// the silence from the next block on, and a newer clip replaces the rest of an older one.
class Track final : public audio::Input {
  public:
    unsigned rate() const noexcept override { return 16000; }
    bool start() noexcept override { return true; }
    int read(audio::Block &block) noexcept override;
    void stop() noexcept override {}

    void say(std::shared_ptr<const Clip> clip) noexcept;
    bool speaking() const noexcept { return clip_ && cursor_ < clip_->size(); }

  private:
    std::shared_ptr<const Clip> clip_;
    std::size_t cursor_ = 0;
};

} // namespace mikrobi::app

#endif
