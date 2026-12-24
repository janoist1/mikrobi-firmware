#include "mikrobi/ports/board_audio.hpp"

#include <algorithm>

namespace mikrobi::ports {
using audio::State;
using hal::Status;
namespace driver = audio::driver;

static_assert(audio::playback_frames == driver::block_frames, "one slot is one DMA buffer");

Status BoardCapture::capture(hal::Request request, hal::Buffer output, hal::SampleRate rate,
                             hal::Receiver<hal::CapturedAudio> receiver) noexcept {
    if (rate.hz != driver::sample_rate.hz) {
        return Status::unsupported;
    }
    if (output.bytes != driver::block_frames * hal::pcm16_frame_bytes) {
        return Status::invalid;
    }
    const auto status = validate(request, output, receiver);
    if (status != Status::ok) {
        return status;
    }
    if (state_ == State::idle) {
        if (duplex_.poll() != Status::ok) {
            return Status::unavailable;
        }
        started_ = false;
    }
    admit(request, output, receiver);
    return Status::ok;
}

void BoardCapture::end_all(Status reason) noexcept {
    for (std::size_t i = 0; i < size_; ++i) {
        if (!jobs_[i].terminal) {
            finish(jobs_[i], reason);
        }
    }
}

void BoardCapture::poll() noexcept {
    for (std::size_t i = 0; i < size_; ++i) {
        if (!jobs_[i].terminal && jobs_[i].request.deadline.expired(clock_.now())) {
            finish(jobs_[i], Status::timed_out);
        }
    }
    for (std::size_t i = 0; i < size_ && state_ == State::running; ++i) {
        if (jobs_[i].terminal) {
            continue;
        }
        driver::Captured info;
        const auto status = duplex_.read(pcm(jobs_[i]), info);
        if (status == Status::busy) {
            break;
        }
        if (status != Status::ok) {
            drain();
            end_all(Status::io_error);
            break;
        }
        if (!started_) {
            started_ = true;
            first_ = info.first.value;
        }
        position_ = info.first.value - first_;
        finish(jobs_[i], Status::ok, driver::block_frames);
    }
    dispatch();
}

void BoardCapture::cancel(hal::Generation through) noexcept {
    if (retire(through)) {
        end_all(Status::cancelled);
        check();
    }
}

Status BoardPlayback::play(hal::Request request, hal::AudioBlock block,
                           hal::Receiver<hal::PlayedAudio> receiver) noexcept {
    if (block.rate.hz != driver::sample_rate.hz) {
        return Status::unsupported;
    }
    if (!block.valid_extent() || block.frames.value > driver::block_frames) {
        return Status::invalid;
    }
    const auto status = validate(request, block.pcm, receiver);
    if (status != Status::ok) {
        return status;
    }
    hal::SamplePosition end;
    if (block.first.value != (state_ == State::idle ? 0 : position_) ||
        !hal::advance(block.first, block.frames, end)) {
        return Status::invalid;
    }
    if (state_ == State::idle) {
        if (duplex_.poll() != Status::ok) {
            return Status::unavailable;
        }
        sealed_ = false;
    }
    admit(request, block.pcm, receiver);
    position_ = end.value;
    accepted_ += block.frames.value;
    if (block.frames.value < driver::block_frames) {
        drain(); // As on the host, a short block is the last one.
    }
    return Status::ok;
}

// The driver gives its results in the order of the writes.
void BoardPlayback::collect() noexcept {
    while (const auto played = duplex_.take()) {
        if (abandoned_ != 0) {
            --abandoned_;
            continue;
        }
        MIKROBI_REQUIRE(in_driver_ != 0);
        --in_driver_;
        for (std::size_t i = 0; i < size_; ++i) {
            if (!jobs_[i].terminal) {
                rendered_ += played->rendered;
                finish(jobs_[i], played->status, played->rendered);
                break;
            }
        }
    }
}

// Ends every job now. What the DMA has already taken will still be sent, so it counts as rendered.
void BoardPlayback::purge(Status reason) noexcept {
    const auto end = [this] { return duplex_.playback().sent() + duplex_.playback().queued(); };
    const auto before = end();
    duplex_.cancel();
    auto dropped = before - std::min(before, end());
    for (auto i = size_; i > 0; --i) {
        auto &job = jobs_[i - 1];
        if (job.terminal) {
            continue;
        }
        const auto lost = std::min<std::uint64_t>(job.sent, dropped);
        dropped -= lost;
        finish(job, reason, job.sent - static_cast<unsigned>(lost));
    }
    abandoned_ += in_driver_;
    in_driver_ = 0;
}

// Looks after the results, so a block that was sent in time does not take its neighbours along.
bool BoardPlayback::expired() noexcept {
    for (std::size_t i = 0; i < size_; ++i) {
        auto &job = jobs_[i];
        if (!job.terminal && job.request.deadline.expired(clock_.now())) {
            if (job.sent != 0) {
                return true;
            }
            finish(job, Status::timed_out);
        }
    }
    return false;
}

void BoardPlayback::write() noexcept {
    for (std::size_t i = 0; i < size_; ++i) {
        auto &job = jobs_[i];
        if (job.terminal || job.sent != 0) {
            continue;
        }
        const auto frames = job.buffer.bytes / hal::pcm16_frame_bytes;
        const auto status = duplex_.write(pcm(job).data(), frames);
        // An error while the transfer still runs means that this one copy came too late. The driver
        // left silence in its place, so the block just sounds later.
        if (status == Status::busy ||
            (status == Status::io_error && duplex_.poll() == Status::ok)) {
            return;
        }
        if (status != Status::ok) {
            drain();
            purge(Status::io_error);
            return;
        }
        job.sent = frames;
        ++in_driver_;
        written_ += frames;
    }
}

void BoardPlayback::poll() noexcept {
    const auto health = duplex_.poll();
    collect();
    if (state_ == State::running || state_ == State::draining) {
        if (health != Status::ok || expired()) {
            drain();
            purge(Status::io_error);
        } else {
            write();
            // Nothing follows, so running dry is no underrun any more.
            if (state_ == State::draining && !sealed_ &&
                std::none_of(jobs_.begin(), jobs_.begin() + size_,
                             [](const Job &job) { return !job.terminal && job.sent == 0; })) {
                sealed_ = true;
                duplex_.seal();
            }
        }
    }
    follow_sound();
    dispatch();
}

void BoardPlayback::cancel(hal::Generation through) noexcept {
    if (retire(through)) {
        purge(Status::cancelled);
        follow_sound();
        check();
    }
}

} // namespace mikrobi::ports
