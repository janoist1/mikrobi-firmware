#ifndef MIKROBI_AUDIO_DRIVER_DUPLEX_HPP
#define MIKROBI_AUDIO_DRIVER_DUPLEX_HPP

#include "mikrobi/audio/driver/capture.hpp"
#include "mikrobi/audio/driver/es8388.hpp"
#include "mikrobi/audio/driver/playback.hpp"

namespace mikrobi::audio::driver {

// What the driver needs from the I2S port, for one task on core 1. The implementation holds no
// decision. Both rings have `ring_blocks` descriptors of `block_frames` frames in internal RAM.
class I2s {
  public:
    virtual ~I2s() = default;

    // Takes the whole port or, on an error, nothing. The master clock runs from here on, but no
    // transfer. The buffers are silent. Close follows a successful open only.
    virtual hal::Status open(Notices &received, Notices &sent) noexcept = 0;
    virtual void close() noexcept = 0;
    // Starts both directions or, on an error, none. From here on the interrupt pushes one notice
    // for each finished descriptor, and then clears a sent one. After stop none comes any more.
    virtual hal::Status start() noexcept = 0;
    virtual void stop() noexcept = 0;

    // Returns at a notice, and at the latest a tick or so after the limit.
    virtual void wait(std::uint32_t limit_us) noexcept = 0;
    virtual hal::MonotonicTime now() const noexcept = 0;
};

// In the order in which they run. The step that failed is the error.
enum class Step : std::uint8_t {
    i2s_open,    // First, because the codec needs the master clock.
    codec_probe, // Repeated, because the settling time of the supply is not known.
    codec_setup, // Muted.
    i2s_start,
    first_blocks, // Samples flow in both directions.
    unmute,
    done,
    codec_lost, // Not a step. For who finds out later that the codec has stopped.
};

struct Outcome {
    Step step{};
    hal::Status status{};
    constexpr bool ok() const noexcept { return step == Step::done; }
};

// Microphone and speaker at the same time. One task on core 1 calls everything. It waits on the
// I2S port for at most 10 ms, then calls `poll`, reads until busy, and writes. After `start`
// nothing here blocks, logs or allocates. The object belongs in internal RAM, for the interrupt.
class Duplex {
  public:
    Duplex(I2s &i2s, Es8388 &codec, unsigned microphone_slot) noexcept
        : i2s_(i2s), codec_(codec), capture_(microphone_slot) {}
    Duplex(const Duplex &) = delete;
    Duplex &operator=(const Duplex &) = delete;

    // Blocks, by calculation 0.1 s. At most 1.5 s, with the undo, if each I2C transfer keeps its
    // limit of 20 ms. The rail is on and the I2C bus open. A failure is undone in reverse order,
    // and then it may be tried again.
    Outcome start() noexcept;
    // Clears the queue, mutes, waits 35 ms for the ramp of the codec, and powers it down. Blocks
    // for 0.17 s at most, under the same condition. Also ends if the codec or the bus is gone, but
    // only a stop before the rail goes off can be a quiet one. Unfinished writes end with an error.
    // Take their results before the next start.
    void stop() noexcept;

    // io_error: no notice came for a whole round, so the transfer stands still. All writes have
    // ended. Only stop and start help. unavailable: not started.
    hal::Status poll() noexcept;

    // busy: no new block yet. A jump in the position is a loss.
    hal::Status read(Block &out, Captured &info) noexcept;

    hal::Status write(const std::int16_t *pcm, std::uint32_t frames) noexcept;
    std::optional<Played> take() noexcept { return playback_.take(); }
    void seal() noexcept { playback_.seal(); }
    void cancel() noexcept;

    const Capture &capture() const noexcept { return capture_; }
    const Playback &playback() const noexcept { return playback_; }
    std::uint64_t stalls() const noexcept { return stalls_; }

  private:
    enum class State : std::uint8_t { off, running, stalled };

    hal::Status run(Step step) noexcept;
    hal::Status probe() noexcept;
    hal::Status await_blocks() noexcept;
    void fade() noexcept;
    void undo(Step failed) noexcept;
    hal::Status health() const noexcept;
    void stall() noexcept;
    auto clock() const noexcept {
        return [this]() noexcept { return i2s_.now(); };
    }

    I2s &i2s_;
    Es8388 &codec_;
    Notices received_{};
    Notices sent_{};
    Capture capture_;
    Playback playback_{};
    State state_ = State::off;
    hal::MonotonicTime heard_{};  // Last sign of life of the microphone side,
    hal::MonotonicTime spoken_{}; // and of the speaker side.
    std::uint64_t heard_blocks_{};
    std::uint64_t spoken_frames_{};
    std::uint64_t stalls_{};
};

} // namespace mikrobi::audio::driver

#endif
