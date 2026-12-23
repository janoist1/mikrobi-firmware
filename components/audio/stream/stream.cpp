#include "mikrobi/audio/stream.hpp"

#include <algorithm>
#include <type_traits>

namespace mikrobi::audio {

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

template class Stream<hal::CapturedAudio>;
template class Stream<hal::PlayedAudio>;
} // namespace mikrobi::audio
