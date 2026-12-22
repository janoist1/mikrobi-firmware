#ifndef MIKROBI_TESTS_FW022_DEVICE_HPP
#define MIKROBI_TESTS_FW022_DEVICE_HPP

#include "mikrobi/audio/playout.hpp"

#include "audio/audio.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace mikrobi::test {
using audio::Pool;
using hal::Status;

struct Clock final : hal::MonotonicClock, opus::Meter {
    std::uint64_t time{};
    hal::MonotonicTime now() const noexcept override { return {time}; }
    opus::Usage read() const noexcept override { return {}; }
};

// The device can retain all DMA buffers through cancellation. Only poll
// dispatches terminal prefixes. Replaying a returned event never frees a slot.
struct Device final : hal::AudioPlayback, audio::PlaybackPool {
    explicit Device(const Clock &) {}
    struct Job {
        hal::Request request;
        hal::AudioBlock block;
        hal::Receiver<hal::PlayedAudio> receiver;
    };
    std::array<Pool::Pcm, 7> pcm{};
    std::array<Job, 7> jobs{};
    unsigned size{}, stops{}, seals{}, limit = 7, prefix{};
    std::uint64_t gaps{}, muted{}, now{}, retired{}, used{};
    bool release{}, fail{}, reuse{};
    Status admission = Status::ok;
    hal::Receiver<hal::PlayedAudio> last{};
    hal::PlayedAudio returned{};

    Pool::Pcm &samples(hal::BufferHandle h) noexcept override {
        for (unsigned i = 0; i < size; ++i) {
            reuse |= jobs[i].block.pcm.handle == h;
        }
        return pcm.at(h.slot - 4U);
    }
    void seal() noexcept override { ++seals; }
    bool idle() const noexcept override { return size == 0; }
    std::uint64_t underruns() const noexcept override { return gaps; }
    std::uint64_t consumed() const noexcept override { return used; }
    Status play(hal::Request r, hal::AudioBlock block,
                hal::Receiver<hal::PlayedAudio> receiver) noexcept override {
        if (size == limit) {
            return Status::busy;
        }
        if (admission != Status::ok) {
            return admission;
        }
        jobs[size++] = {r, block, receiver};
        return Status::ok;
    }
    void cancel(hal::Generation id) noexcept override {
        ++stops;
        retired = id.value;
        muted = now;
    }
    void poll() noexcept override {
        if (!release || !size) {
            return;
        }
        const auto head = jobs[0];
        std::move(jobs.begin() + 1, jobs.begin() + size, jobs.begin());
        --size;
        const auto op = head.request.operation;
        const auto result = op.generation.value <= retired ? Status::cancelled
                                                           : (fail ? Status::io_error : Status::ok);
        const auto count = result == Status::ok ? head.block.pcm.bytes / 2 : prefix;
        prefix = 0;
        used += count;
        returned = {{{op, result}, head.block.pcm.handle, count * 2}, {count}};
        last = head.receiver;
        last.notify(last.context, returned);
    }
};

} // namespace mikrobi::test

#endif
