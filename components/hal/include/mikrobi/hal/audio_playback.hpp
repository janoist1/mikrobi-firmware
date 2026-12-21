#ifndef MIKROBI_HAL_AUDIO_PLAYBACK_HPP
#define MIKROBI_HAL_AUDIO_PLAYBACK_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct AudioBlock {
    Buffer pcm{};
    SamplePosition first{};
    SampleDuration frames{};
    SampleRate rate{};

    constexpr bool valid_extent() const noexcept {
        return frames.value != 0 && pcm16_extent_matches(pcm.bytes, frames);
    }
};

struct PlayedAudio {
    BufferCompletion transfer{};
    SampleDuration rendered{};
};

// Play signed mono PCM16 (native endian) in submitted order. The caller supplies sample
// positions on a generation-local render clock. Empty or mismatched extents are invalid
// (pcm.bytes must equal frames * 2). Completion measures the actual prefix
// rendered by the device stream (not acoustic output). Success renders the whole block.
// A failed, cancelled or expired block can have rendered a prefix. On all outcomes,
// rendered is at most the submitted frames and transfer.bytes equals rendered * 2.
// Deliver terminal callbacks in submission order. Cancel drops queued audio and stops
// the active stream at the earliest safe device boundary. Follows AsyncPort
// context and ownership. Additional failures: unsupported rate, io_error (device failure).
class AudioPlayback : public AsyncPort {
  public:
    virtual Status play(Request request, AudioBlock input,
                        Receiver<PlayedAudio> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
