#include "media.hpp"

#include <algorithm>

namespace mikrobi::app {
using hal::Status;

Status PlaybackTap::play(hal::Request request, hal::AudioBlock block,
                         hal::Receiver<hal::PlayedAudio> receiver) noexcept {
    auto hash = digest_;
    if (pool_.available(block.pcm.handle) && block.frames.value <= audio::playback_frames) {
        const auto &pcm = pool_.samples(block.pcm.handle);
        for (std::size_t i = 0; i < block.frames.value; ++i) {
            const auto sample = static_cast<std::uint16_t>(pcm[i]);
            hash = (hash ^ (sample & 0xffU)) * 1099511628211ULL;
            hash = (hash ^ (sample >> 8U)) * 1099511628211ULL;
        }
    }
    const auto status = port_.play(request, block, receiver);
    if (status == Status::ok) {
        digest_ = hash;
        samples_ += block.frames.value;
    }
    return status;
}

std::uint64_t HostSound::consumed() const noexcept {
    const auto written = playback_.counts().host_frames;
    const auto waiting = output_.queued(false); // Negative after a device error.
    return waiting > 0 ? written - std::min(written, std::uint64_t(waiting)) : written;
}

} // namespace mikrobi::app
