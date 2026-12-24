#include "mikrobi/app/remote_voice.hpp"

#include <cstring>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::app {
using audio::CaptureStatus;
using hal::Status;

// The caller.

bool RemoteVoice::lost() noexcept {
    timeouts_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

RemoteVoice::Block *RemoteVoice::prepare(Call call) noexcept {
    const auto owner = owner_.load(std::memory_order_acquire);
    if (owner == Owner::audio) {
        lost();
        return nullptr;
    }
    MIKROBI_INVARIANT(owner != Owner::posted);
    // A late answer of a call that has failed already. Nobody wants it any more.
    owner_.store(Owner::caller, std::memory_order_relaxed);
    block_.call = call;
    return &block_;
}

bool RemoteVoice::send() noexcept {
    const auto start = clock_.now().us;
    owner_.store(Owner::posted, std::memory_order_release);
    bells_.ring_audio();
    while (owner_.load(std::memory_order_acquire) != Owner::answered) {
        const auto passed = clock_.now().us - start;
        if (passed >= limit_us) {
            // Take the call back, unless the audio task has begun with it.
            auto expected = Owner::posted;
            if (owner_.compare_exchange_strong(expected, Owner::caller,
                                               std::memory_order_acq_rel) ||
                expected != Owner::answered) {
                return lost();
            }
            break;
        }
        bells_.await_audio(static_cast<std::uint32_t>(limit_us - passed));
    }
    owner_.store(Owner::caller, std::memory_order_relaxed);
    seen_ = block_.seen;
    return true;
}

void RemoteVoice::send_only(Call call) noexcept {
    if (!prepare(call) || !send()) {
        deaf_ = true;
    }
}

bool RemoteVoice::configure(const Format &format) noexcept {
    auto *block = prepare(Call::configure);
    if (!block) {
        return false;
    }
    block->format = format;
    if (!send() || !block->good) {
        return false;
    }
    deaf_ = false; // It closes the capture as well.
    return true;
}

Status RemoteVoice::poll() noexcept {
    const auto *block = prepare(Call::poll);
    return block && send() ? block->status : Status::io_error;
}

void RemoteVoice::follow(diag::Attempt attempt) noexcept {
    if (auto *block = prepare(Call::follow)) {
        block->attempt = attempt;
        send(); // Only a measurement.
    }
}

void RemoteVoice::arm(std::uint64_t mark) noexcept {
    deaf_ = true;
    if (auto *block = prepare(Call::arm)) {
        block->time = mark;
        deaf_ = !send();
    }
}

void RemoteVoice::arm_resume() noexcept {
    deaf_ = false;
    send_only(Call::arm_resume);
}

std::optional<wire::Count> RemoteVoice::open() noexcept {
    auto *block = deaf_ ? nullptr : prepare(Call::open);
    if (!block) {
        return std::nullopt;
    }
    if (!send()) {
        deaf_ = true; // It may have opened. Only a new start is clean.
        return std::nullopt;
    }
    return block->opened;
}

void RemoteVoice::upload(wire::Count stream) noexcept {
    auto *block = prepare(Call::upload);
    if (block) {
        block->count = stream;
    }
    if (!block || !send()) {
        deaf_ = true;
    }
}

CaptureStatus RemoteVoice::encode(Upload &out) noexcept {
    auto *block = deaf_ ? nullptr : prepare(Call::encode);
    if (!block || !send()) {
        deaf_ = true; // A lost packet would be a hole.
        return CaptureStatus::invalid;
    }
    if (block->capture == CaptureStatus::ok) {
        out.size = block->packet.size;
        std::memcpy(out.bytes.data(), block->packet.bytes.data(), out.size);
    }
    return block->capture;
}

void RemoteVoice::finish() noexcept { send_only(Call::finish); }

// Whatever was lost before belongs to a capture that is over now.
void RemoteVoice::close_upload() noexcept {
    deaf_ = false;
    send_only(Call::close_upload);
}

Status RemoteVoice::begin(wire::Count stream) noexcept {
    auto *block = deaf_ ? nullptr : prepare(Call::begin); // The microphone may still be open.
    if (!block) {
        return Status::io_error;
    }
    block->count = stream;
    return send() ? block->status : Status::io_error;
}

Status RemoteVoice::packet(const wire::Header &header, wire::Text payload) noexcept {
    auto *block = prepare(Call::packet);
    if (!block) {
        return Status::io_error;
    }
    if (payload.size() > block->packet.bytes.size()) {
        return Status::invalid;
    }
    block->header = header;
    block->packet.size = payload.size();
    std::memcpy(block->packet.bytes.data(), payload.data(), payload.size());
    return send() ? block->status : Status::io_error;
}

Status RemoteVoice::end(wire::MediaEnd boundary) noexcept {
    auto *block = prepare(Call::end);
    if (!block) {
        return Status::io_error;
    }
    block->boundary = boundary;
    return send() ? block->status : Status::io_error;
}

std::optional<wire::Playout> RemoteVoice::report() noexcept {
    const auto *block = prepare(Call::report);
    return block && send() ? block->report : std::nullopt;
}

Voice::Muted RemoteVoice::mute(wire::Count reported, std::uint64_t detected_us) noexcept {
    auto *block = prepare(Call::mute);
    if (!block) {
        return {reported, false};
    }
    block->count = reported;
    block->time = detected_us;
    return send() ? block->muted : Muted{reported, false};
}

void RemoteVoice::cue(cues::Cue what) noexcept {
    if (auto *block = prepare(Call::cue)) {
        block->cue = what;
        send(); // Without an answer there is just no sound.
    }
}

// The audio task.

void RemoteVoice::serve(Voice &voice) noexcept {
    const auto status = voice.poll();
    failure_ = failure_ == Status::ok ? status : failure_;
    auto expected = Owner::posted;
    if (!owner_.compare_exchange_strong(expected, Owner::audio, std::memory_order_acq_rel)) {
        return;
    }
    run(voice);
    block_.seen = {voice.heard(),    voice.uploaded(), voice.level(),
                   voice.finished(), voice.full(),     voice.sounding()};
    owner_.store(Owner::answered, std::memory_order_release);
    bells_.ring_caller();
}

void RemoteVoice::run(Voice &voice) noexcept {
    switch (block_.call) {
    case Call::configure:
        block_.good = voice.configure(block_.format);
        break;
    case Call::poll:
        block_.status = failure_;
        failure_ = Status::ok;
        break;
    case Call::follow:
        voice.follow(block_.attempt);
        break;
    case Call::arm:
        voice.arm(block_.time);
        break;
    case Call::arm_resume:
        voice.arm_resume();
        break;
    case Call::open:
        block_.opened = voice.open();
        break;
    case Call::upload:
        voice.upload(block_.count);
        break;
    case Call::encode:
        block_.capture = voice.encode(block_.packet);
        break;
    case Call::finish:
        voice.finish();
        break;
    case Call::close_upload:
        voice.close_upload();
        break;
    default:
        run_reply(voice);
        break;
    }
}

void RemoteVoice::run_reply(Voice &voice) noexcept {
    switch (block_.call) {
    case Call::begin:
        failure_ = Status::ok; // Of an earlier reply.
        block_.status = voice.begin(block_.count);
        break;
    case Call::packet:
        block_.status = voice.packet(block_.header, block_.packet.text());
        break;
    case Call::end:
        block_.status = voice.end(block_.boundary);
        break;
    case Call::report:
        block_.report = voice.report();
        break;
    case Call::cue:
        voice.cue(block_.cue);
        break;
    default:
        MIKROBI_INVARIANT(block_.call == Call::mute);
        block_.muted = voice.mute(block_.count, block_.time);
        break;
    }
}

} // namespace mikrobi::app
