#include "audio.hpp"

#include <algorithm>
#include <cstdlib>
#include <numeric>

namespace mikrobi::audio {
namespace {
// Box resampling. Treat each input sample as constant over its interval and
// average overlaps with each output interval on a common integer grid.
// A full 10 ms block ends exactly on both clocks. Round a final tail up,
// shortening its last averaging interval instead of appending silence.
// Widths are <=480, so even full-scale weighted sums fit a signed int.
unsigned convert(const std::int16_t *src, unsigned frames, unsigned from, std::int16_t *dst,
                 unsigned to) noexcept {
    MIKROBI_REQUIRE(frames && frames <= from && from <= 480 && to && to <= 480);
    const auto end = frames * to;
    unsigned written = 0;
    for (unsigned start = 0; start < end; start += from) {
        const auto limit = std::min(start + from, end);
        int sum = 0;
        for (auto pos = start; pos < limit;) {
            const auto index = pos / to;
            const auto next = std::min(limit, (index + 1) * to);
            sum += src[index] * static_cast<int>(next - pos);
            pos = next;
        }
        dst[written++] = static_cast<std::int16_t>(sum / static_cast<int>(limit - start));
    }
    MIKROBI_ENSURE(written <= to && (frames != from || written == to));
    return written;
}
} // namespace

bool Output::set_device_period(int frames, int device_hz) noexcept {
    if (frames <= 0 || device_hz <= 0 || !supported(rate_hz)) {
        return false;
    }
    const auto hz = static_cast<unsigned>(device_hz);
    const auto scaled = (static_cast<std::uint64_t>(frames) * rate_hz + hz - 1) / hz;
    if (scaled > max_period_ticks * (rate_hz / 100)) {
        return false;
    }
    period_frames_ = static_cast<unsigned>(scaled);
    MIKROBI_ENSURE(period_frames_ > 0 && period_frames_ <= max_period_ticks * (rate_hz / 100));
    return true;
}

bool NumericSink::write(const Block &block, unsigned frames) noexcept {
    if (frames > block.size()) {
        return false;
    }
    peak = std::accumulate(block.begin(), block.begin() + frames, peak,
                           [](int current, std::int16_t sample) {
                               return std::max(current, std::abs(static_cast<int>(sample)));
                           });
    frames_seen += frames;
    return true;
}

int Microphone::read(Block &block) noexcept {
    if (overrun_ || !supported(rate_)) {
        return -1;
    }
    const int bytes = static_cast<int>(rate_ / 100 * 2);
    const int available = available_bytes();
    if (backlog_exceeded(available)) {
        return -1;
    }
    if (available < bytes) {
        return wait;
    }
    const int got = receive(block, bytes);
    return got == bytes && !overrun_ ? got / 2 : -1;
}

Status Capture::capture(hal::Request request, hal::Buffer output, hal::SampleRate rate,
                        hal::Receiver<hal::CapturedAudio> receiver) noexcept {
    if (rate.hz != 16000 || !supported(rate_)) {
        return Status::unsupported;
    }
    if (output.bytes != capture_frames * 2) {
        return Status::invalid;
    }
    const auto status = validate(request, output, receiver);
    if (status != Status::ok) {
        return status;
    }
    if (state_ == State::idle && !input_.start()) {
        return Status::unavailable;
    }
    admit(request, output, receiver);
    return Status::ok;
}

bool Capture::consume() noexcept {
    Block samples{};
    const auto n = input_.read(samples);
    if (n == Input::wait) {
        MIKROBI_INVARIANT(input_.pacing == Pacing::device);
        return false;
    }
    const auto full = rate_ / 100;
    if (n > 0 && static_cast<unsigned>(n) <= full) {
        const auto got = static_cast<unsigned>(n);
        counts_.host_frames += got;
        Pool::Pcm discard{};
        auto &target = size_ ? pcm(jobs_[0]) : discard;
        const auto frames = convert(samples.data(), got, full, target.data(), capture_frames);
        if (size_) {
            finish(jobs_[0], Status::ok, frames);
        } else {
            counts_.lost_frames += frames;
        }
        position_ += frames;
        if (got == full) {
            return true;
        }
        ++counts_.short_reads;
    }
    drain();
    for (std::size_t i = 0; i < size_; ++i) {
        if (!jobs_[i].terminal) {
            finish(jobs_[i], Status::io_error);
        }
    }
    return false;
}

void Capture::poll() noexcept {
    if (state_ == State::idle) {
        return;
    }
    for (std::size_t i = 0; i < size_; ++i) {
        auto &job = jobs_[i];
        if (!job.terminal && job.request.deadline.expired(clock_.now())) {
            finish(job, Status::timed_out);
        }
    }
    const auto before = state_;
    dispatch();
    const bool live = input_.pacing == Pacing::device;
    if (state_ != State::idle && (live || tick())) {
        const bool full = consume();
        dispatch();
        // One catch-up block absorbs device drift at a 10 ms owner cadence.
        // Leave it buffered if the owner has no second loan ready.
        if (live && full && size_) {
            consume();
            dispatch();
        }
    }
    if (state_ == State::idle && before != State::cancelled) {
        input_.stop();
    }
}

void Capture::cancel(hal::Generation through) noexcept {
    if (retire(through)) {
        input_.stop();
        for (std::size_t i = 0; i < size_; ++i) {
            if (!jobs_[i].terminal) {
                finish(jobs_[i], Status::cancelled);
            }
        }
        check();
    }
}

Status Playback::play(hal::Request request, hal::AudioBlock block,
                      hal::Receiver<hal::PlayedAudio> receiver) noexcept {
    if (block.rate.hz != 24000 || !supported(rate_)) {
        return Status::unsupported;
    }
    if (output_.pacing == Pacing::device && !output_.period_frames_) {
        return Status::unavailable;
    }
    if (!block.valid_extent() || block.frames.value > playback_frames) {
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
    admit(request, block.pcm, receiver);
    position_ = end.value;
    // A short final block seals this timeline. Only its tail may round up.
    if (block.frames.value < playback_frames) {
        drain();
    }
    return Status::ok;
}

// Only the stream's unconsumed suffix remains queued. Walk backwards so a
// partially consumed head never credits a later block. A timeout in the
// device queue requires a purge. Fail affected neighbours instead of replaying.
void Playback::observe(Status reason) noexcept {
    int pending = output_.queued(reason != Status::ok);
    if (pending < 0) {
        pending = output_.queued(true);
        if (reason != Status::cancelled) {
            reason = Status::io_error;
            drain();
        }
    }
    pending_ = reason == Status::ok ? static_cast<unsigned>(pending) : 0;
    for (auto i = size_; i > 0; --i) {
        auto &job = jobs_[i - 1];
        if (job.terminal) {
            continue;
        }
        const auto left =
            pending < 0 ? job.sent : std::min(job.sent, static_cast<unsigned>(pending));
        if (pending >= 0) {
            pending -= static_cast<int>(left);
        }
        if (reason == Status::ok && (!job.sent || left)) {
            continue;
        }
        const auto total = job.buffer.bytes / 2;
        const auto frames =
            left ? (job.sent - left) * playback_frames / (rate_ / 100) : (job.sent ? total : 0U);
        const bool complete = job.sent && !left && reason == Status::io_error;
        finish(job, complete ? Status::ok : reason, std::min(frames, total));
    }
}

void Playback::send(Job *next) noexcept {
    MIKROBI_REQUIRE(next ? !next->terminal && !next->sent : !pending_);
    Block samples{};
    auto frames = rate_ / 100;
    if (next) {
        frames = convert(pcm(*next).data(), next->buffer.bytes / 2, playback_frames, samples.data(),
                         frames);
    }
    if (!output_.write(samples, frames)) {
        observe(Status::io_error);
        drain();
        return;
    }
    if (output_.pacing == Pacing::stepped) { // It counts as played at once.
        sounds_ = next ? loudness(pcm(*next).data(), next->buffer.bytes / 2) : std::uint8_t{0};
    }
    if (next) {
        next->sent = frames;
    } else {
        ++counts_.underruns;
        counts_.silence_frames += frames;
    }
    pending_ += frames;
    counts_.host_frames += frames;
    flushed_ = false;
}

// File sinks accept one block per tick. The device consumes independently.
// Keep one block beyond the next device pull, rounding up to whole blocks.
void Playback::fill() noexcept {
    const bool live = output_.pacing == Pacing::device;
    if (!live && !tick()) {
        return;
    }
    const unsigned target = output_.period_frames_ + rate_ / 100;
    for (std::size_t i = 0; i < size_; ++i) {
        auto &job = jobs_[i];
        if (!job.terminal && !job.sent) {
            if (live && pending_ >= target) {
                return;
            }
            send(&job);
            if (!live || job.terminal) {
                return;
            }
            MIKROBI_INVARIANT(pending_ < target + rate_ / 100);
        }
    }
    if (state_ == State::running && !pending_) {
        send(nullptr);
    }
}

// Observe consumption first. A late observation still times out in finish(),
// but a fully consumed loan cannot require purging its neighbours.
bool Playback::expire() noexcept {
    for (std::size_t i = 0; i < size_; ++i) {
        auto &job = jobs_[i];
        if (!job.terminal && job.request.deadline.expired(clock_.now())) {
            if (job.sent) {
                observe(Status::io_error);
                return true;
            }
            finish(job, Status::timed_out);
        }
    }
    return false;
}

void Playback::poll() noexcept {
    const auto gaps = output_.short_pulls_.exchange(0);
    counts_.device_underruns += gaps;
    counts_.underruns += gaps;
    if (state_ == State::idle || state_ == State::cancelled) {
        sounds_ = 0;
        dispatch();
        return;
    }
    observe(Status::ok);
    if (!expire()) {
        fill();
    }
    const bool unsent = std::any_of(jobs_.begin(), jobs_.begin() + size_,
                                    [](const Job &job) { return !job.terminal && !job.sent; });
    // SDL can retain a resampling tail indefinitely without another write.
    const bool tail = pending_ && pending_ < rate_ / 100;
    const bool final = state_ == State::draining && !unsent;
    output_.monitoring_ = output_.pacing == Pacing::device && !final;
    if (!unsent && (final || tail) && !flushed_) {
        flushed_ = true;
        if (!output_.flush()) {
            observe(Status::io_error);
        }
    }
    observe(Status::ok);
    if (output_.pacing == Pacing::device) {
        follow_sound();
    }
    dispatch(pending_ != 0);
}

void Playback::cancel(hal::Generation through) noexcept {
    if (retire(through)) {
        output_.monitoring_ = false;
        observe(Status::cancelled);
        sounds_ = 0;
        check();
    }
}
} // namespace mikrobi::audio
