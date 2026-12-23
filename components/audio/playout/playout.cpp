#include "mikrobi/audio/playout.hpp"

#include <algorithm>

namespace mikrobi::audio {
using hal::Status;

namespace {
constexpr auto down = opus::Direction::down;
constexpr unsigned samples_per_ms = 24;
constexpr unsigned block = 240;
constexpr unsigned report_interval_us = 200000;
} // namespace

Playout::Playout(opus::Codec &codec, unsigned frame_ms, const hal::MonotonicClock &clock,
                 hal::AudioPlayback &port, PlaybackPool &pool, hal::BufferHandle first) noexcept
    : codec_(codec), frame_(frame_ms * samples_per_ms), clock_(clock), port_(port), pool_(pool),
      first_(first) {
    MIKROBI_REQUIRE(frame_ms == 20 || frame_ms == 40 || frame_ms == 60);
    MIKROBI_REQUIRE(first.slot <= UINT16_MAX - (slots - 1));
    check();
}

Playout::~Playout() { MIKROBI_INVARIANT(!live() && phase_ != Phase::stopping && !loans_); }

unsigned Playout::prime_packets() const noexcept {
    const auto ms = frame_ / samples_per_ms;
    return std::min(100 / ms, (target_ms_ + ms - 1) / ms);
}

Status Playout::begin(PlaybackStream stream) noexcept {
    if (!stream.generation.value || !stream.id || stream.id % 2) {
        return Status::invalid;
    }
    if (stream.generation.value <= stream_.generation.value) {
        return Status::stale;
    }
    if (live() || phase_ == Phase::stopping || !pool_.idle() || codec_.depth(opus::Direction::up)) {
        return Status::busy;
    }
    const auto result = codec_.open(down, stream.generation);
    if (result != Status::ok) {
        return result;
    }
    if (stream.id <= stream_.id) {
        target_ms_ = 40;
        stable_ = 0;
    }
    stream_ = stream;
    phase_ = Phase::priming;
    goal_ = prime_packets();
    accepted_ = valid_ = submitted_ = played_ = head_ = 0;
    padded_ = ended_ = sealed_ = abort_transport_ = false;
    failure_ = Status::ok;
    initial_gaps_ = gaps_ = pool_.underruns();
    report_us_ = clock_.now().us;
    MIKROBI_ENSURE(live() && !loans_ && codec_.depth(down) == 0);
    check();
    return Status::ok;
}

// Freeze each prime goal. Grow by a tick pair on late arrivals and reduce
// only after eight paced intervals. An initial burst is no proof of stability.
void Playout::arrival(std::uint64_t now) noexcept {
    if (accepted_) {
        const auto period = frame_ / samples_per_ms * 1000;
        const auto elapsed = now - arrival_us_;
        if (elapsed > period + 5000) {
            target_ms_ = std::min(100U, target_ms_ + 20);
            stable_ = 0;
        } else if (elapsed < period - 5000) {
            stable_ = 0;
        } else if (++stable_ == 8) {
            target_ms_ = std::max(20U, target_ms_ - 20);
            stable_ = 0;
        }
    }
    arrival_us_ = now;
}

Status Playout::packet(hal::Generation generation, wire::Header header,
                       const opus::Packet &data) noexcept {
    if (!live() || !matches({generation, header.stream})) {
        return Status::stale;
    }
    if (ended_ || padded_ || header.seq != accepted_ || header.sample != valid_) {
        return fail(Status::invalid);
    }
    if (full()) {
        ++overflows_;
        return Status::busy;
    }
    const auto result = codec_.download(generation, data, header.final);
    if (result != Status::ok) {
        return fail(result);
    }
    const auto now = clock_.now().us;
    // The hold for a prime and the wait for a port that refuses start here. Later arrivals
    // never extend either.
    if (played_ == valid_) {
        held_us_ = progress_us_ = now;
    }
    arrival(now);
    ++accepted_;
    padded_ = header.final;
    if (!padded_) {
        valid_ += frame_;
    }
    MIKROBI_ENSURE(accepted_ == header.seq + 1);
    check();
    return Status::ok;
}

void Playout::seal() noexcept {
    if (ended_ && submitted_ == valid_ && !sealed_) {
        if (submitted_) {
            pool_.seal();
            // A late media_end may follow the very last TX callback.
            // Let the port retire this generation before the drain report.
            if (!loans_) {
                port_.poll();
            }
        }
        sealed_ = true;
    }
}

Status Playout::end(PlaybackStream stream, wire::MediaEnd boundary) noexcept {
    if (!live() || !matches(stream)) {
        return Status::stale;
    }
    if (ended_ || boundary.packets != accepted_) {
        return fail(Status::invalid);
    }
    const auto result = codec_.finish(stream.generation, {boundary.samples});
    if (result != Status::ok) {
        return fail(result);
    }
    if (played_ == valid_) {
        progress_us_ = clock_.now().us; // From here on only the device can be late.
    }
    valid_ = boundary.samples;
    ended_ = true;
    padded_ = false;
    seal();
    check();
    return Status::ok;
}

Status Playout::cancel(PlaybackStream stream, hal::MonotonicTime detected) noexcept {
    if (!stream.id || !matches(stream)) {
        return Status::stale;
    }
    MIKROBI_REQUIRE(detected.us <= clock_.now().us);
    if (live()) {
        phase_ = Phase::stopping;
        abort_us_ = detected.us;
        port_.cancel(stream.generation);
        codec_.cancel(down, stream.generation);
        decoded_.valid = {};
        MIKROBI_ENSURE(!live() && codec_.depth(down) == 0);
        return poll();
    }
    if (phase_ == Phase::stopping) {
        // A local failure can fence between an earlier detection and its cancel.
        abort_us_ = std::min(abort_us_, detected.us);
        return abort_status(abort_us_);
    }
    // A crossed peer cancel can require a new write after local TX has stopped.
    return abort_status(detected.us);
}

Status Playout::abort_status(std::uint64_t detected_us) noexcept {
    MIKROBI_REQUIRE(!live());
    if (clock_.now().us - detected_us >= abort_trigger_us) {
        abort_transport_ = true;
    }
    return abort_transport_ ? Status::timed_out : Status::ok;
}

std::optional<wire::Cancelled> Playout::cancelled(PlaybackStream stream) const noexcept {
    if (!matches(stream) || (phase_ != Phase::fenced && phase_ != Phase::drained)) {
        return std::nullopt;
    }
    return wire::Cancelled{stream.id, played_};
}

Status Playout::fail(Status why) noexcept {
    MIKROBI_REQUIRE(live() && why != Status::ok);
    cancel(stream_, clock_.now());
    return why;
}

void Playout::complete(void *owner, const hal::PlayedAudio &event) noexcept {
    auto &p = *static_cast<Playout *>(owner);
    const auto &result = event.transfer.result;
    const auto &loan = p.queue_[p.head_];
    if (!p.loans_ || !(loan.op == result.operation)) {
        return;
    }
    MIKROBI_REQUIRE(
        event.transfer.buffer ==
        (hal::BufferHandle{p.first_.pool, static_cast<std::uint16_t>(p.first_.slot + p.head_)}));
    MIKROBI_REQUIRE(hal::pcm16_extent_matches(event.transfer.bytes, event.rendered));
    MIKROBI_REQUIRE(event.rendered.value <= loan.samples);
    MIKROBI_REQUIRE(result.status != Status::ok || event.rendered.value == loan.samples);
    p.played_ += static_cast<wire::Count>(event.rendered.value);
    p.head_ = (p.head_ + 1) % slots;
    --p.loans_;
    if (p.live() && result.status != Status::ok) {
        p.failure_ = result.status;
    }
    p.check();
}

Status Playout::submit() noexcept {
    const auto slot = (head_ + loans_) % slots;
    const hal::BufferHandle handle{first_.pool, static_cast<std::uint16_t>(first_.slot + slot)};
    MIKROBI_REQUIRE(loans_ < slots && decoded_.first.value <= submitted_);
    const auto offset = submitted_ - decoded_.first.value;
    MIKROBI_REQUIRE(offset < decoded_.valid.value);
    const auto n = std::min(block, static_cast<unsigned>(decoded_.valid.value - offset));
    std::copy_n(decoded_.pcm.data() + offset, n, pool_.samples(handle).data());
    const hal::AudioBlock audio{{handle, n * 2}, {submitted_}, {n}, {24000}};
    const hal::Operation op{stream_.generation, submitted_ / block + 1};
    // The progress watchdog applies to the whole FIFO, not each request's age.
    const auto status = port_.play({op, {{UINT64_MAX}}}, audio, {this, complete});
    if (status == Status::ok) {
        // An idle device gets its full window from the first block it may play.
        // Each such restart needs an admitted loan, so it cannot repeat without TX.
        if (!loans_) {
            progress_us_ = clock_.now().us;
        }
        queue_[slot] = {op, n};
        ++loans_;
        submitted_ += n;
        if (offset + n == decoded_.valid.value) {
            decoded_.valid = {};
        }
    }
    MIKROBI_ENSURE(status != Status::ok || (loans_ && submitted_ <= valid_));
    return status;
}

// Keep every loan slot filled while media is buffered. The loans hold at most
// 70 ms of hot PCM, plus the one decoded frame being split into blocks. A lower
// decode threshold would let a 60 ms frame wait until a slow device runs dry.
Status Playout::refill() noexcept {
    const auto held = valid_ - played_;
    if (phase_ == Phase::priming && !ended_ && held < goal_ * frame_ &&
        (!held || clock_.now().us - held_us_ < prime_hold_us)) {
        return Status::ok;
    }
    phase_ = Phase::playing;
    while (loans_ < slots && submitted_ < valid_) {
        if (!decoded_.valid.value) {
            const auto status = codec_.step({submitted_ - played_}, decoded_);
            if (status != Status::ok) {
                return fail(status);
            }
            MIKROBI_REQUIRE(decoded_.direction == down && decoded_.first.value == submitted_);
            MIKROBI_REQUIRE(decoded_.valid.value ==
                            std::min<wire::Count>(frame_, valid_ - submitted_));
            MIKROBI_REQUIRE(decoded_.generation.value == stream_.generation.value);
        }
        const auto status = submit();
        if (status == Status::busy) {
            break;
        }
        if (status != Status::ok) {
            return fail(status);
        }
    }
    seal();
    check();
    return Status::ok;
}

// Only a gap in running playback is evidence for a larger prime. Silence while
// priming is the cost of the last gap, even if this pump just resumed playback.
void Playout::observe_gaps(bool running) noexcept {
    const auto count = pool_.underruns();
    MIKROBI_REQUIRE(count >= gaps_);
    if (count > gaps_ && running && !ended_) {
        stable_ = 0;
        target_ms_ = std::min(100U, target_ms_ + 20);
        if (!loans_) {
            phase_ = Phase::priming;
            goal_ = prime_packets();
            held_us_ = clock_.now().us;
        }
    }
    gaps_ = count;
}

// Loans complete per block, so the device counter supplies progress within one.
// Without a loan or a sealed tail before the poll, the device rendered only
// underrun silence, which must not hide a port that refuses media.
void Playout::observe_progress(bool rendering) noexcept {
    const auto count = pool_.consumed();
    if (count != consumed_ && rendering) {
        progress_us_ = clock_.now().us;
    }
    consumed_ = count;
}

Status Playout::poll() noexcept {
    if (phase_ == Phase::stopping) {
        port_.poll();
        if (!loans_ && pool_.idle()) {
            phase_ = Phase::fenced;
        }
        check();
        // This wake still owes a deadline check even if it returned the last loan.
        return abort_status(abort_us_);
    }
    if (!live()) {
        return abort_transport_ ? Status::timed_out : Status::ok;
    }
    // Hand over buffered media first. The port fills a dry device with silence.
    const bool running = phase_ == Phase::playing;
    const auto status = refill();
    if (status != Status::ok) {
        return status;
    }
    // Neither the HAL nor the device counter timestamps progress. Observe it
    // before the deadline so the device always gets its full window.
    const bool rendering = loans_ || sealed_;
    port_.poll();
    if (failure_ != Status::ok) {
        return fail(failure_);
    }
    observe_progress(rendering);
    const auto now = clock_.now().us;
    const bool owed = played_ < valid_ || (sealed_ && !pool_.idle());
    const bool silent = accepted_ && !ended_ && now - arrival_us_ >= network_limit_us;
    if (silent || (owed && now - progress_us_ >= device_limit_us)) {
        return fail(Status::timed_out);
    }
    observe_gaps(running);
    return refill();
}

std::optional<Report> Playout::report() noexcept {
    if (!live()) {
        return std::nullopt;
    }
    const bool drained = sealed_ && !loans_ && played_ == valid_ && pool_.idle();
    const auto elapsed = clock_.now().us - report_us_;
    if (!drained && elapsed < report_interval_us) {
        return std::nullopt;
    }
    report_us_ += elapsed - elapsed % report_interval_us;
    if (drained) {
        phase_ = Phase::drained;
        codec_.cancel(down, stream_.generation);
    }
    check();
    // Read the port, since sealing polls it outside the pump.
    const auto gaps = std::min<std::uint64_t>(UINT32_MAX, pool_.underruns() - initial_gaps_);
    return Report{stream_,
                  {accepted_, played_, (valid_ - played_) / samples_per_ms,
                   static_cast<wire::Count>(gaps), drained}};
}
} // namespace mikrobi::audio
