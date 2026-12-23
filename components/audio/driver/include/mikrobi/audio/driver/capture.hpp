#ifndef MIKROBI_AUDIO_DRIVER_CAPTURE_HPP
#define MIKROBI_AUDIO_DRIVER_CAPTURE_HPP

#include "mikrobi/audio/driver/ring.hpp"

namespace mikrobi::audio::driver {

struct CaptureCounts {
    std::uint64_t blocks;  // Good ones, delivered.
    std::uint64_t missed;  // No notice came for them.
    std::uint64_t overrun; // The DMA may have written over them before or during the copy.
    std::uint64_t shorted; // Transfers with the wrong size.
    std::uint64_t failed;  // Notices without a known buffer.
};

struct Captured {
    hal::SamplePosition first; // Counts on through lost blocks.
    hal::MonotonicTime at;     // When the first sample was taken, at the DMA.
};

// The microphone side. One task owns it.
class Capture {
  public:
    explicit Capture(unsigned microphone_slot) noexcept;

    // Copies the next good block. `clock` gives the current time. Looks at no more notices than the
    // queue holds, so it ends even if the blocks come faster than the copies.
    template <typename Clock>
    bool read(Notices &notices, Clock clock, Block &out, Captured &info) noexcept {
        Notice notice{};
        for (std::uint32_t i = 0; i < Notices::capacity && notices.pop(notice); ++i) {
            if (accept(notice)) {
                if (intact(clock())) {
                    copy(out);
                    if (intact(clock())) {
                        info = delivered();
                        return true;
                    }
                }
                ++counts_.overrun;
            }
        }
        return false;
    }

    bool ready() const noexcept { return ring_.ready(); }
    std::uint64_t completed() const noexcept { return ring_.completed(); }
    const CaptureCounts &counts() const noexcept { return counts_; }
    void restart() noexcept { ring_ = {}; } // Positions start again. The counts stay.

  private:
    bool accept(const Notice &notice) noexcept;
    bool intact(hal::MonotonicTime now) const noexcept;
    void copy(Block &out) const noexcept;
    Captured delivered() noexcept;

    const unsigned slot_;
    Ring ring_{};
    CaptureCounts counts_{};
};

} // namespace mikrobi::audio::driver

#endif
