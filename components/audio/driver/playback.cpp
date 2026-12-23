#include "mikrobi/audio/driver/playback.hpp"

#include "mikrobi/contract/contract.hpp"

#include <algorithm>

namespace mikrobi::audio::driver {
using hal::Status;

namespace {
// The DMA reads ahead into its FIFO, by calculation 1.3 ms.
constexpr std::uint32_t read_ahead_us = 1'400;
// A block that starts sooner than this is out of reach. The difference is the time for the copy.
constexpr std::uint32_t guard_us = 2'000;
static_assert(guard_us > read_ahead_us);
} // namespace

void Playback::update(Notices &notices) noexcept {
    Notice notice{};
    while (notices.pop(notice)) {
        const auto result = ring_.advance(notice);
        if (result != Ring::Result::done) {
            counts_.failed += result == Ring::Result::failed ? 1 : 0;
            continue;
        }
        counts_.shorted += notice.bytes != block_bytes ? 1 : 0;
        if (const auto skipped = ring_.skipped(); skipped != 0) {
            // The interrupt clears a sent buffer, but it did not come for these. Without this,
            // their old sound would come back in the next round. Nothing new is in them yet,
            // because no write reaches that far.
            counts_.missed += skipped;
            const auto last = ring_.completed() - 1;
            silence((last - std::min<std::uint64_t>(skipped, ring_blocks - 1)) * block_frames,
                    last * block_frames);
        }
    }
    if (open_ && !dry_ && sent() >= written_) {
        dry_ = true;
        ++counts_.underruns;
    }
}

// When the DMA begins with this block.
std::uint64_t Playback::starts(std::uint64_t block) const noexcept {
    return ring_.end().us + (block - ring_.completed()) * block_us;
}

bool Playback::begun(std::uint64_t block, hal::MonotonicTime now) const noexcept {
    return now.us + read_ahead_us >= starts(block);
}

// The first frame that can still be changed. Always the start of a block.
std::uint64_t Playback::earliest(hal::MonotonicTime now) const noexcept {
    const auto end = ring_.end().us;
    const auto ahead = (now.us > end ? now.us - end : 0) + guard_us;
    return (ring_.completed() + ahead / block_us + 1) * block_frames;
}

void Playback::silence(std::uint64_t from, std::uint64_t to) noexcept {
    each_part(from, to, [](std::int16_t *samples, std::uint32_t count) {
        std::fill_n(samples, count * frame_slots, std::int16_t{0});
    });
}

void Playback::end_gap(std::uint64_t at) noexcept {
    if (open_ && at > written_) {
        counts_.silence += at - written_;
        counts_.underruns += dry_ ? 0 : 1;
    }
    dry_ = false;
}

Status Playback::place(hal::MonotonicTime now, const std::int16_t *pcm,
                       std::uint32_t frames) noexcept {
    if (pcm == nullptr || frames == 0 || frames > block_frames) {
        return Status::invalid;
    }
    if (!ready()) {
        return Status::unavailable;
    }
    const auto first = std::max(written_, earliest(now));
    // The buffer that was sent last belongs to the interrupt, which clears it.
    const auto limit = (ring_.completed() + ring_blocks - 1) * block_frames;
    if (used_ == writes_.size() || first + frames > limit) {
        return Status::busy;
    }
    end_gap(first);
    open_ = true;
    each_part(first, first + frames, [&pcm](std::int16_t *samples, std::uint32_t count) {
        for (; count != 0; --count, ++pcm) {
            samples = std::fill_n(samples, frame_slots, *pcm);
        }
    });
    write_at(used_++) = {first, frames, Status::ok};
    written_ = first + frames;
    return Status::ok;
}

// A copy that ended too late may have been sent in part. It counts as not sent at all.
Status Playback::settle(hal::MonotonicTime now) noexcept {
    const auto &last = write_at(used_ - 1);
    if (!begun(last.first / block_frames, now)) {
        return Status::ok;
    }
    ++counts_.late;
    silence(last.first, written_);
    --used_;
    return Status::io_error;
}

std::optional<Played> Playback::take() noexcept {
    if (used_ == 0) {
        return std::nullopt;
    }
    const auto &oldest = write_at(0);
    if (oldest.frames != 0 && sent() < oldest.first + oldest.frames) {
        return std::nullopt;
    }
    const Played played{oldest.status, oldest.frames};
    head_ = (head_ + 1) % writes_.size();
    --used_;
    return played;
}

void Playback::seal() noexcept {
    end_gap(sent());
    open_ = false;
}

std::optional<std::uint64_t> Playback::drop(hal::MonotonicTime now, Status result) noexcept {
    if (!ready()) {
        return std::nullopt;
    }
    seal();
    const auto cut = earliest(now);
    if (written_ <= cut) {
        return std::nullopt; // The DMA has all of it already.
    }
    silence(cut, written_);
    for (unsigned i = 0; i < used_; ++i) {
        auto &entry = write_at(i);
        if (entry.first + entry.frames > cut) {
            entry.frames = static_cast<std::uint32_t>(cut > entry.first ? cut - entry.first : 0);
            entry.status = result;
        }
    }
    written_ = cut;
    return cut;
}

void Playback::fail() noexcept {
    seal();
    for (unsigned i = 0; i < used_; ++i) {
        auto &entry = write_at(i);
        if (entry.first + entry.frames > sent()) {
            entry.frames =
                static_cast<std::uint32_t>(sent() > entry.first ? sent() - entry.first : 0);
            entry.status = Status::io_error;
        }
    }
    written_ = std::min(written_, sent());
    if (ready()) {
        silence(sent(), sent() + ring_blocks * block_frames);
    }
}

void Playback::restart() noexcept {
    MIKROBI_REQUIRE(idle());
    ring_ = {};
    written_ = 0;
}

} // namespace mikrobi::audio::driver
