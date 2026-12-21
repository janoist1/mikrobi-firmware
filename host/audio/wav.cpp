#include "wav.hpp"

#include <algorithm>
#include <cstring>

namespace mikrobi::audio {
namespace {
unsigned word(const std::uint8_t *p) noexcept { return p[0] | (static_cast<unsigned>(p[1]) << 8); }
unsigned size32(const std::uint8_t *p) noexcept { return word(p) | (word(p + 2) << 16); }
int sample(const std::uint8_t *p) noexcept {
    const auto raw = static_cast<int>(word(p));
    return raw < 32768 ? raw : raw - 65536;
}
bool tag(const std::uint8_t *p, const char *id) noexcept { return std::memcmp(p, id, 4) == 0; }
bool valid_format(const std::uint8_t *fmt, unsigned rate, unsigned channels) noexcept {
    return word(fmt) == 1 && (channels == 1 || channels == 2) && supported(rate) &&
           size32(fmt + 8) == rate * channels * 2 && word(fmt + 12) == channels * 2 &&
           word(fmt + 14) == 16;
}
} // namespace

// Accept only a single canonical PCM fmt before a single nonempty data chunk.
// Skip bounded metadata including its required odd-length padding.
Wav::Wav(const std::uint8_t *file, std::size_t length) noexcept {
    if (!file || length < 12 || !tag(file, "RIFF") || size32(file + 4) != length - 8 ||
        !tag(file + 8, "WAVE")) {
        return;
    }
    unsigned rate = 0;
    for (std::size_t pos = 12; pos < length;) {
        if (length - pos < 8) {
            return;
        }
        const auto *id = file + pos;
        const auto size = size32(id + 4);
        pos += 8;
        if (size > length - pos) {
            return;
        }
        const auto *chunk = file + pos;
        if (tag(id, "fmt ")) {
            if (rate || size != 16) {
                return;
            }
            rate = size32(chunk + 4);
            channels_ = word(chunk + 2);
            if (!valid_format(chunk, rate, channels_)) {
                return;
            }
        } else if (tag(id, "data")) {
            if (!rate || data_ || !size || size % (channels_ * 2)) {
                return;
            }
            data_ = chunk;
            frames_ = size / (channels_ * 2);
        }
        pos += size;
        if (size % 2) {
            if (pos == length || file[pos] != 0) {
                return;
            }
            ++pos;
        }
    }
    if (data_) {
        rate_ = rate;
    }
}

int Wav::read(Block &block) noexcept {
    MIKROBI_INVARIANT(cursor_ <= frames_);
    const auto frames = std::min<std::size_t>(frames_ - cursor_, rate_ / 100);
    for (std::size_t i = 0; i < frames; ++i) {
        const auto *frame = data_ + cursor_ * channels_ * 2;
        const int left = sample(frame);
        const int mono = channels_ == 2 ? (left + sample(frame + 2)) / 2 : left;
        block[i] = static_cast<std::int16_t>(mono);
        ++cursor_;
    }
    MIKROBI_ENSURE(cursor_ <= frames_);
    return static_cast<int>(frames);
}
} // namespace mikrobi::audio
