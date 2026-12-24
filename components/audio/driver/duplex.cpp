#include "mikrobi/audio/driver/duplex.hpp"

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::audio::driver {
using hal::Status;

namespace {
// Choices of this driver, not facts of the board.
constexpr std::uint32_t probe_limit_us = 300'000;
constexpr std::uint32_t probe_pause_us = 10'000;
constexpr std::uint32_t first_blocks_limit_us = 300'000;
// The soft ramp of the codec takes 32 ms at most. It needs the clocks, so the port still runs.
constexpr std::uint32_t ramp_us = 35'000;
constexpr std::uint32_t stall_us = ring_blocks * block_us;
} // namespace

Outcome Duplex::start() noexcept {
    if (state_ != State::off || !playback_.idle()) {
        return {Step::i2s_open, Status::busy};
    }
    received_.clear();
    sent_.clear();
    capture_.restart();
    playback_.restart();
    for (auto step = Step::i2s_open; step != Step::done;
         step = static_cast<Step>(static_cast<std::uint8_t>(step) + 1)) {
        const auto status = run(step);
        if (status != Status::ok) {
            undo(step);
            return {step, status};
        }
    }
    heard_ = spoken_ = i2s_.now();
    heard_blocks_ = capture_.completed();
    spoken_frames_ = playback_.sent();
    state_ = State::running;
    return {Step::done, Status::ok};
}

Status Duplex::run(Step step) noexcept {
    switch (step) {
    case Step::i2s_open:
        return i2s_.open(received_, sent_);
    case Step::codec_probe:
        return probe();
    case Step::codec_setup:
        return codec_.start();
    case Step::i2s_start:
        return i2s_.start();
    case Step::first_blocks:
        return await_blocks();
    case Step::unmute:
        return codec_.mute(false);
    case Step::done:
    case Step::codec_lost:
        break;
    }
    return Status::invalid;
}

Status Duplex::probe() noexcept {
    const hal::Deadline deadline{{i2s_.now().us + probe_limit_us}};
    auto status = codec_.probe();
    while (status != Status::ok && !deadline.expired(i2s_.now())) {
        i2s_.wait(probe_pause_us);
        status = codec_.probe();
    }
    return status;
}

Status Duplex::await_blocks() noexcept {
    const hal::Deadline deadline{{i2s_.now().us + first_blocks_limit_us}};
    Block block;
    Captured info;
    bool heard = false;
    while (!heard || !playback_.ready()) {
        if (deadline.expired(i2s_.now())) {
            return Status::timed_out;
        }
        i2s_.wait(block_us);
        playback_.update(sent_);
        heard = capture_.read(received_, clock(), block, info) || heard;
    }
    return Status::ok;
}

// Waits in any case, because a mute without an answer may have arrived.
void Duplex::fade() noexcept {
    playback_.update(sent_);
    playback_.cancel(clock(), Status::io_error);
    codec_.mute(true);
    const hal::Deadline deadline{{i2s_.now().us + ramp_us}};
    for (auto now = i2s_.now(); !deadline.expired(now); now = i2s_.now()) {
        i2s_.wait(static_cast<std::uint32_t>(deadline.at.us - now.us));
        playback_.update(sent_); // Clears what a lost notice left in the ring.
    }
}

// The codec goes first, so that nobody hears the clocks stop. Its set-up may have ended half way.
void Duplex::undo(Step failed) noexcept {
    if (failed >= Step::unmute) {
        fade();
    }
    if (failed >= Step::codec_setup) {
        codec_.stop();
    }
    if (failed > Step::i2s_start) {
        i2s_.stop();
        playback_.update(sent_);
        playback_.fail();
    }
    if (failed > Step::i2s_open) {
        i2s_.close();
    }
}

void Duplex::stop() noexcept {
    if (state_ != State::off) {
        undo(Step::done);
        state_ = State::off;
    }
}

Status Duplex::health() const noexcept {
    switch (state_) {
    case State::off:
        return Status::unavailable;
    case State::running:
        return Status::ok;
    case State::stalled:
        break;
    }
    return Status::io_error;
}

void Duplex::stall() noexcept {
    ++stalls_;
    playback_.fail();
    state_ = State::stalled;
}

// Looks for new notices before it judges, so a task that was held up itself sees no stall.
Status Duplex::poll() noexcept {
    if (state_ == State::running) {
        playback_.update(sent_);
        const auto now = i2s_.now();
        if (playback_.sent() != spoken_frames_) {
            spoken_frames_ = playback_.sent();
            spoken_ = now;
        } else if (now.us - spoken_.us >= stall_us) {
            stall();
        }
    }
    return health();
}

Status Duplex::read(Block &out, Captured &info) noexcept {
    if (state_ != State::running) {
        return health();
    }
    const bool good = capture_.read(received_, clock(), out, info);
    const auto now = i2s_.now();
    if (capture_.completed() != heard_blocks_) {
        heard_blocks_ = capture_.completed();
        heard_ = now;
    } else if (now.us - heard_.us >= stall_us) {
        stall();
        return health();
    }
    return good ? Status::ok : Status::busy;
}

Status Duplex::write(const std::int16_t *pcm, std::uint32_t frames) noexcept {
    return state_ == State::running ? playback_.write(clock(), pcm, frames) : health();
}

void Duplex::cancel() noexcept {
    if (state_ == State::running) {
        playback_.cancel(clock());
    }
}

} // namespace mikrobi::audio::driver
