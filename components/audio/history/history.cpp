#include "mikrobi/audio/history.hpp"

#include <algorithm>

namespace mikrobi::audio {

using hal::Status;

Status History::push(hal::SamplePosition first, const SpeechBlock &speech,
                     bool discontinuity) noexcept {
    check();
    hal::SamplePosition end;
    if (first.value % speech.size() != 0 || !hal::advance(first, {speech.size()}, end)) {
        return Status::invalid;
    }
    if (first.value < next_) {
        return Status::stale;
    }

    const bool gap = discontinuity || first.value != next_;
    if (gap) {
        oldest_ = first.value;
    }
    // A tick divides the ring exactly. Only the reader can straddle the wrap.
    const auto offset = first.value % ring_.size();
    MIKROBI_REQUIRE(offset + speech.size() <= ring_.size());
    std::copy(speech.begin(), speech.end(), ring_.data() + offset);
    next_ = end.value;
    if (next_ - oldest_ > ring_.size()) {
        oldest_ = next_ - ring_.size();
    }

    if (state_ == State::reading) {
        constexpr auto live_limit = 3200U;
        const auto live = next_ - std::max(cursor_, prefix_end_);
        if (gap || cursor_ < oldest_ || live > live_limit) {
            state_ = State::lost;
        }
    }
    MIKROBI_ENSURE(next_ - first.value == speech.size());
    check();
    return Status::ok;
}

Status History::playback(hal::Generation id) noexcept {
    check();
    if (id.value == 0) {
        return Status::invalid;
    }
    if (id.value <= generation_) {
        return Status::stale;
    }
    if (playing_ != 0 || state_ == State::reading || state_ == State::lost) {
        return Status::busy;
    }
    generation_ = id.value;
    playing_ = id.value;
    playback_start_ = next_;
    state_ = State::resumable;
    MIKROBI_ENSURE(playing_ != 0 && playing_ == generation_);
    return Status::ok;
}

Status History::drain(hal::Generation id, hal::SamplePosition end) noexcept {
    check();
    if (id.value == 0 || id.value != playing_) {
        return Status::stale;
    }
    hal::SamplePosition cutoff;
    if (end.value < playback_start_ || !hal::advance(end, tail_, cutoff)) {
        return Status::invalid;
    }
    // Back-to-back cues may finish while capture is still behind the previous tail.
    clean_ = std::max(clean_, cutoff.value);
    playing_ = 0;
    MIKROBI_ENSURE(clean_ >= end.value && clean_ - end.value >= tail_.value);
    return Status::ok;
}

Opening History::wake(hal::Generation id, hal::SamplePosition first) noexcept {
    check();
    if (id.value == 0 || first.value > next_) {
        return {CaptureStatus::invalid};
    }
    if (id.value <= generation_) {
        return {CaptureStatus::stale};
    }
    if (playing_ != 0 || state_ == State::reading || state_ == State::lost) {
        return {CaptureStatus::busy};
    }
    generation_ = id.value;
    return open(first.value);
}

Opening History::resume(hal::Generation id) noexcept {
    check();
    if (id.value != generation_ || state_ != State::resumable) {
        return {CaptureStatus::stale};
    }
    if (playing_ != 0 || next_ < clean_) {
        return {CaptureStatus::wait};
    }
    return open(clean_);
}

Opening History::open(std::uint64_t first) noexcept {
    MIKROBI_REQUIRE(playing_ == 0 && first <= next_ && generation_ != 0);
    if (first < oldest_ || first < clean_) {
        state_ = State::idle;
        return {CaptureStatus::retry_capture};
    }
    cursor_ = first;
    prefix_end_ = next_;
    state_ = State::reading;
    MIKROBI_ENSURE(prefix_end_ - cursor_ <= ring_.size());
    check();
    return {CaptureStatus::ok, {first}, static_cast<std::uint16_t>(prefix_end_ - first)};
}

Read History::read(hal::Generation id, SpeechBlock &out) noexcept {
    check();
    if (id.value != generation_ || state_ == State::idle || state_ == State::resumable) {
        return {CaptureStatus::stale};
    }
    if (state_ == State::lost) {
        return {CaptureStatus::retry_capture};
    }
    if (cursor_ == next_) {
        return {CaptureStatus::wait};
    }

    MIKROBI_REQUIRE(state_ == State::reading && cursor_ < next_);
    const auto first = cursor_;
    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(out.size(), next_ - first));
    const auto offset = static_cast<std::size_t>(first % ring_.size());
    const auto contiguous = std::min<std::size_t>(count, ring_.size() - offset);
    std::copy_n(ring_.data() + offset, contiguous, out.data());
    std::copy_n(ring_.data(), count - contiguous, out.data() + contiguous);
    cursor_ += count;
    MIKROBI_ENSURE(first < cursor_ && cursor_ <= next_ && cursor_ - first == count);
    return {CaptureStatus::ok, {first}, count};
}

void History::fence(hal::Generation through) noexcept {
    check();
    if (through.value < generation_ || (through.value == generation_ && state_ == State::idle)) {
        return;
    }
    generation_ = through.value;
    oldest_ = next_;
    state_ = State::idle;
    MIKROBI_ENSURE(state_ == State::idle && oldest_ == next_);
}

} // namespace mikrobi::audio
