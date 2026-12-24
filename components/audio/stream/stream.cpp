#include "mikrobi/audio/stream.hpp"

#include <algorithm>
#include <type_traits>

namespace mikrobi::audio {

// The mean magnitude on a logarithmic scale. Integers only, and cheap enough for each block.
std::uint8_t loudness(const std::int16_t *pcm, std::size_t frames) noexcept {
    constexpr std::uint32_t quiet = 7, octaves = 5; // From 2^7 to 2^12.
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < frames; ++i) {
        const std::int32_t sample = pcm[i];
        sum += static_cast<std::uint32_t>(sample < 0 ? -sample : sample);
    }
    const auto mean = frames == 0 ? 0 : sum / static_cast<std::uint32_t>(frames);
    if (mean < 1U << quiet) {
        return 0;
    }
    std::uint32_t octave = quiet;
    while (mean >> (octave + 1) != 0) {
        ++octave;
    }
    const auto part = ((mean - (1U << octave)) << 8U) >> octave; // Of this octave, 0 to 255.
    const auto level = ((octave - quiet) * 256 + part) * 255 / (octaves * 256);
    return static_cast<std::uint8_t>(std::min<std::uint32_t>(level, 255));
}

template <class Event>
Status Stream<Event>::validate(const hal::Request &request, hal::Buffer buffer,
                               hal::Receiver<Event> receiver) noexcept {
    const auto op = request.operation;
    const auto gen = op.generation.value;
    if (gen == 0 || op.sequence == 0 || !receiver.notify) {
        return Status::invalid;
    }
    if (gen <= retired_ || gen < latest_.generation.value) {
        return Status::stale;
    }
    if ((gen == latest_.generation.value && op.sequence <= latest_.sequence) ||
        !pool_.available(buffer.handle)) {
        return Status::invalid;
    }
    if (request.deadline.expired(clock_.now())) {
        return Status::timed_out;
    }
    if (size_ == limit_ ||
        (state_ != State::idle && (state_ != State::running || gen != latest_.generation.value))) {
        ++counts_.busy;
        return Status::busy;
    }
    return Status::ok;
}

template <class Event>
void Stream<Event>::admit(hal::Request request, hal::Buffer buffer,
                          hal::Receiver<Event> receiver) noexcept {
    MIKROBI_REQUIRE(pool_.available(buffer.handle) && size_ < limit_);
    MIKROBI_REQUIRE(state_ == State::idle || state_ == State::running);
    if (state_ == State::idle) {
        last_tick_ = clock_.now().us;
        position_ = 0;
        state_ = State::running;
    }
    pool_.loaned_[buffer.handle.slot] = true;
    latest_ = request.operation;
    jobs_[size_++] = Job{request, buffer, receiver};
    ++counts_.accepted;
    MIKROBI_ENSURE(!pool_.available(buffer.handle) && state_ == State::running);
    check();
}

template <class Event> void Stream<Event>::drain() noexcept {
    if (state_ == State::running) {
        state_ = State::draining;
    }
    MIKROBI_ENSURE(state_ != State::running);
    check();
}

template <class Event> bool Stream<Event>::retire(hal::Generation through) noexcept {
    retired_ = std::max(retired_, through.value);
    if (through.value < latest_.generation.value || state_ == State::idle ||
        state_ == State::cancelled) {
        return false;
    }
    state_ = State::cancelled;
    MIKROBI_ENSURE(retired_ >= latest_.generation.value);
    return true;
}

// One quantum per poll bounds work even after a clock jump. Pump again to catch up.
template <class Event> bool Stream<Event>::tick() noexcept {
    if (clock_.now().us - last_tick_ < tick_us) {
        return false;
    }
    last_tick_ += tick_us;
    return true;
}

template <class Event>
void Stream<Event>::finish(Job &job, Status result, unsigned frames) noexcept {
    MIKROBI_REQUIRE(!job.terminal && frames * 2 <= job.buffer.bytes);
    const auto status = job.request.deadline.expired(clock_.now()) ? Status::timed_out : result;
    if constexpr (std::is_same_v<Event, hal::CapturedAudio>) {
        if (status != Status::ok) {
            frames = 0;
        }
        job.event.frames = {frames};
        job.event.first = {frames ? position_ : 0};
    } else {
        job.event.rendered = {frames};
    }
    job.event.transfer = {{job.request.operation, status}, job.buffer.handle, frames * 2};
    counts_.core_frames += frames;
    job.terminal = status;
    MIKROBI_ENSURE(job.terminal && job.event.transfer.bytes <= job.buffer.bytes);
}

template <class Event> void Stream<Event>::dispatch(bool waiting) noexcept {
    check();
    while (size_ && jobs_[0].terminal) {
        const auto done = jobs_[0];
        MIKROBI_REQUIRE(!pool_.available(done.buffer.handle));
        std::move(jobs_.begin() + 1, jobs_.begin() + size_, jobs_.begin());
        jobs_[--size_] = {};
        ++counts_.returned;
        pool_.loaned_[done.buffer.handle.slot] = false;
        MIKROBI_ENSURE(pool_.available(done.buffer.handle));
        done.receiver.notify(done.receiver.context, done.event);
    }
    if (!size_ && !waiting && (state_ == State::cancelled || state_ == State::draining)) {
        if (state_ == State::draining) {
            ++counts_.drains;
        }
        retired_ = std::max(retired_, latest_.generation.value);
        state_ = State::idle;
    }
    check();
}

template <class Event> void Stream<Event>::follow_sound() noexcept {
    const auto end = jobs_.begin() + size_;
    const auto job = std::find_if(jobs_.begin(), end,
                                  [](const Job &each) { return !each.terminal && each.sent != 0; });
    if (job == end) {
        sounds_ = 0;
        measured_ = {};
    } else if (!(job->request.operation == measured_)) {
        measured_ = job->request.operation;
        sounds_ = loudness(pcm(*job).data(), job->buffer.bytes / hal::pcm16_frame_bytes);
    }
}

template class Stream<hal::CapturedAudio>;
template class Stream<hal::PlayedAudio>;
} // namespace mikrobi::audio
