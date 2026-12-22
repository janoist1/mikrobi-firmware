#include "track.hpp"

#include <algorithm>

#include "audio/wav.hpp"

namespace mikrobi::app {

Clip load_clip(const std::vector<std::uint8_t> &file) {
    audio::Wav wav(file.data(), file.size());
    Clip clip;
    if (wav.rate() != 16000 || !wav.start()) {
        return clip;
    }
    audio::Block block{};
    for (int frames = wav.read(block); frames > 0; frames = wav.read(block)) {
        clip.insert(clip.end(), block.begin(), block.begin() + frames);
    }
    return clip;
}

void Track::say(std::shared_ptr<const Clip> clip) noexcept {
    clip_ = std::move(clip);
    cursor_ = 0;
}

int Track::read(audio::Block &block) noexcept {
    constexpr std::size_t frames = audio::capture_frames;
    std::fill_n(block.begin(), frames, std::int16_t{0});
    if (speaking()) {
        const auto count = std::min(frames, clip_->size() - cursor_);
        std::copy_n(clip_->begin() + static_cast<std::ptrdiff_t>(cursor_), count, block.begin());
        cursor_ += count;
    }
    return static_cast<int>(frames);
}

} // namespace mikrobi::app
