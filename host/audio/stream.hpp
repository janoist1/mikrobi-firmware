#ifndef MIKROBI_HOST_AUDIO_STREAM_HPP
#define MIKROBI_HOST_AUDIO_STREAM_HPP

#include "mikrobi/audio/stream.hpp"

namespace mikrobi::audio {

class SteppedClock final : public hal::MonotonicClock {
  public:
    hal::MonotonicTime now() const noexcept override { return now_; }
    void step() noexcept {
        MIKROBI_REQUIRE(now_.us <= UINT64_MAX - tick_us);
        now_.us += tick_us;
    }

  private:
    hal::MonotonicTime now_{};
};

} // namespace mikrobi::audio
#endif
