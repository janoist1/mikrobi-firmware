#ifndef MIKROBI_HOST_AUDIO_STREAM_HPP
#define MIKROBI_HOST_AUDIO_STREAM_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/audio_capture.hpp"
#include "mikrobi/hal/audio_playback.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

namespace mikrobi::audio {

using hal::Status;
enum class State { idle, running, draining, cancelled };

struct Counts {
    std::uint64_t accepted{}, returned{}, busy{}, drains{};
    std::uint64_t short_reads{}, lost_frames{}, underruns{}, silence_frames{};
    std::uint64_t host_frames{}, core_frames{}, device_underruns{};
};

constexpr unsigned tick_us = 10000;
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

constexpr unsigned capture_frames = 160;
constexpr unsigned playback_frames = 240;
constexpr std::size_t normal_loans = 4;
// Allow a device period of up to five ticks, one tick of reserve and
// one partially consumed loan. The four capture slots remain independent.
constexpr unsigned max_period_ticks = 5;
constexpr std::size_t live_playback_loans = max_period_ticks + 2;

// Composition and both ports share one pool and one serialized owner.
// Only the core may access a free slot. Only its borrowing port may access a loan.
class Pool {
  public:
    using Pcm = std::array<std::int16_t, playback_frames>;
    explicit Pool(std::uint16_t id = 1) noexcept : id_(id) {}
    Pool(const Pool &) = delete;
    Pool &operator=(const Pool &) = delete;

    bool available(hal::BufferHandle h) const noexcept {
        return h.pool == id_ && h.slot < slots_.size() && !loaned_[h.slot];
    }
    Pcm &samples(hal::BufferHandle h) noexcept {
        MIKROBI_REQUIRE(available(h));
        return slots_[h.slot];
    }

  private:
    template <class Event> friend class Stream;
    std::uint16_t id_;
    std::array<Pcm, normal_loans + live_playback_loans> slots_{};
    std::array<bool, normal_loans + live_playback_loans> loaned_{};
};

// A generation runs alone. Admission starts it. Drain seals the FIFO until idle.
// Cancel fences immediately, retaining loans in cancelled until owner poll.
// A new generation can start once all preceding loans have returned.
template <class Event> class Stream {
  public:
    Stream(Pool &pool, const hal::MonotonicClock &clock, std::size_t limit = normal_loans) noexcept
        : pool_(pool), clock_(clock), limit_(limit) {
        MIKROBI_REQUIRE(limit_ > 0 && limit_ <= jobs_.size());
    }
    Stream(const Stream &) = delete;
    Stream &operator=(const Stream &) = delete;
    ~Stream() { MIKROBI_INVARIANT(size_ == 0 && state_ == State::idle); }

    State state() const noexcept { return state_; }
    const Counts &counts() const noexcept { return counts_; }
    void drain() noexcept;

  protected:
    struct Job {
        hal::Request request{};
        hal::Buffer buffer{};
        hal::Receiver<Event> receiver{};
        Event event{};
        std::optional<Status> terminal{};
        unsigned sent{};
    };

    // Failure leaves IDs and ownership unchanged. Success lends exactly one slot.
    Status validate(const hal::Request &request, hal::Buffer buffer,
                    hal::Receiver<Event> receiver) noexcept;
    void admit(hal::Request request, hal::Buffer buffer, hal::Receiver<Event> receiver) noexcept;
    // Commit once. Only dispatch removes the terminal prefix and hands back slots.
    void finish(Job &job, Status result, unsigned frames = 0) noexcept;
    void dispatch(bool waiting = false) noexcept;
    bool retire(hal::Generation through) noexcept;
    bool tick() noexcept;
    Pool::Pcm &pcm(const Job &job) noexcept {
        MIKROBI_REQUIRE(!job.terminal && !pool_.available(job.buffer.handle));
        return pool_.slots_[job.buffer.handle.slot];
    }

    void check() const noexcept {
        MIKROBI_INVARIANT(size_ <= limit_ && counts_.accepted == counts_.returned + size_);
        MIKROBI_INVARIANT(state_ != State::idle || size_ == 0);
        for (std::size_t i = 0; i < size_; ++i) {
            MIKROBI_INVARIANT(!pool_.available(jobs_[i].buffer.handle));
            MIKROBI_INVARIANT(jobs_[i].request.operation.generation.value ==
                              latest_.generation.value);
            MIKROBI_INVARIANT(state_ != State::cancelled || jobs_[i].terminal.has_value());
        }
    }

    Pool &pool_;
    const hal::MonotonicClock &clock_;
    const std::size_t limit_;
    std::array<Job, live_playback_loans> jobs_{};
    std::size_t size_{};
    Counts counts_{};
    State state_ = State::idle;
    hal::Operation latest_{};
    std::uint64_t retired_{}, last_tick_{}, position_{};
};
} // namespace mikrobi::audio
#endif
