#ifndef MIKROBI_HOST_AUDIO_HPP
#define MIKROBI_HOST_AUDIO_HPP

#include "stream.hpp"
#include <atomic>

namespace mikrobi::audio {

using Block = std::array<std::int16_t, 480>;
constexpr bool supported(unsigned rate) noexcept {
    return rate == 16000 || rate == 24000 || rate == 44100 || rate == 48000;
}

enum class Pacing { stepped, device };

// Boundaries are borrowed for the port lifetime. No retained pointers to blocks.
// read returns up to rate/100 mono frames. Zero means EOF, wait means no complete tick.
struct Input {
    explicit Input(Pacing mode = Pacing::stepped) noexcept : pacing(mode) {}
    const Pacing pacing;
    virtual ~Input() = default;
    static constexpr int wait = -2;
    virtual unsigned rate() const noexcept = 0;
    virtual bool start() noexcept = 0;
    virtual int read(Block &block) noexcept = 0;
    virtual void stop() noexcept = 0;
};

// queued(true) measures remaining frames and purges them at the same stream boundary.
// A negative result indicates a device error. flush releases any resampler tail.
struct Output {
    explicit Output(unsigned rate, Pacing mode = Pacing::stepped) noexcept
        : rate_hz(rate), pacing(mode) {}
    const unsigned rate_hz;
    const Pacing pacing;
    virtual ~Output() = default;
    virtual bool write(const Block &block, unsigned frames) noexcept = 0;
    virtual int queued(bool discard) noexcept = 0;
    virtual bool flush() noexcept = 0;

  protected:
    // Set on open, before admitting playback. Reject periods over 50 ms.
    // Success records the period rounded up in stream frames.
    bool set_device_period(int frames, int device_hz) noexcept;
    // The device callback may only publish counts. A positive SDL request
    // means the current queue cannot supply a pull without additional data.
    void on_pull(int additional_bytes) noexcept {
        if (additional_bytes > 0 && monitoring_) {
            ++short_pulls_;
        }
    }

  private:
    friend class Playback;
    unsigned period_frames_{};
    std::atomic<bool> monitoring_{false};
    std::atomic<unsigned> short_pulls_{0};
};

class NumericSink final : public Output {
  public:
    explicit NumericSink(unsigned rate) noexcept : Output(rate) {}
    bool write(const Block &block, unsigned frames) noexcept override;
    int queued(bool) noexcept override { return 0; }
    bool flush() noexcept override { return true; }
    std::uint64_t frames_seen{};
    int peak{};
};

enum class MicToken { disabled, enable };
class Microphone : public Input {
  public:
    explicit Microphone(unsigned rate) noexcept : Input(Pacing::device), rate_(rate) {}
    unsigned rate() const noexcept final { return rate_; }
    bool start() noexcept final {
        overrun_ = false;
        return resume();
    }
    int read(Block &block) noexcept final;
    // Only explicit consent can reach the recording device opener.
    Status open(MicToken token = MicToken::disabled) noexcept {
        if (token != MicToken::enable) {
            return Status::unavailable;
        }
        if (!supported(rate_)) {
            return Status::unsupported;
        }
        return open_device() ? Status::ok : Status::io_error;
    }

  protected:
    // Called by the recording thread. Limit pending PCM16 to 100 ms and fail
    // the generation on overflow so that the core cannot splice across gaps.
    // Both SDL amounts describe this put. Query the stream under the callback lock.
    bool on_put(int, int) noexcept { return backlog_exceeded(available_bytes()); }

  private:
    bool backlog_exceeded(int bytes) noexcept {
        if (bytes < 0 || bytes > static_cast<int>(rate_ / 5)) {
            overrun_ = true;
        }
        return overrun_;
    }

    const unsigned rate_;
    std::atomic<bool> overrun_{false};
    virtual bool resume() noexcept = 0;
    virtual int available_bytes() noexcept = 0;
    virtual int receive(Block &block, int bytes) noexcept = 0;
    virtual bool open_device() noexcept = 0;
};

class Capture final : public hal::AudioCapture, public Stream<hal::CapturedAudio> {
  public:
    Capture(Pool &pool, const hal::MonotonicClock &clock, Input &input) noexcept
        : Stream(pool, clock), input_(input), rate_(input.rate()) {}
    Status capture(hal::Request request, hal::Buffer output, hal::SampleRate rate,
                   hal::Receiver<hal::CapturedAudio> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    bool consume() noexcept;
    Input &input_;
    unsigned rate_;
};

class Playback final : public hal::AudioPlayback, public Stream<hal::PlayedAudio> {
  public:
    Playback(Pool &pool, const hal::MonotonicClock &clock, Output &output) noexcept
        : Stream(pool, clock, output.pacing == Pacing::device ? live_playback_loans : normal_loans),
          output_(output), rate_(output.rate_hz) {}
    Status play(hal::Request request, hal::AudioBlock block,
                hal::Receiver<hal::PlayedAudio> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    void observe(Status reason) noexcept;
    bool expire() noexcept;
    void fill() noexcept;
    void send(Job *next) noexcept;
    Output &output_;
    unsigned rate_;
    unsigned pending_{};
    bool flushed_{};
};

} // namespace mikrobi::audio
#endif
