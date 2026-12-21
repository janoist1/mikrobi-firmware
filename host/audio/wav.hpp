#ifndef MIKROBI_HOST_AUDIO_WAV_HPP
#define MIKROBI_HOST_AUDIO_WAV_HPP

#include "audio.hpp"

namespace mikrobi::audio {
// Load a synthetic file before entering the pump. The immutable bytes must outlive
// the reader. Malformed files have rate zero and cannot start.
class Wav final : public Input {
  public:
    Wav(const std::uint8_t *file, std::size_t length) noexcept;
    unsigned rate() const noexcept override { return rate_; }
    // Every admitted generation starts at sample zero, even after cancel or EOF.
    bool start() noexcept override {
        cursor_ = 0;
        MIKROBI_ENSURE(cursor_ == 0);
        return rate_ != 0;
    }
    int read(Block &block) noexcept override;
    void stop() noexcept override {}

  private:
    const std::uint8_t *data_{};
    std::size_t frames_{}, cursor_{};
    unsigned rate_{}, channels_{};
};
} // namespace mikrobi::audio
#endif
