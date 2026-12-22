#include "media.hpp"

#include <algorithm>
#include <cstring>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::app {
using audio::CaptureStatus;
using hal::Status;

namespace {
constexpr auto up = opus::Direction::up;
constexpr hal::BufferHandle first_playback_slot{1, audio::normal_loans};
// The capture clock can trail real sound by the block being recorded and the one being delivered.
constexpr std::uint64_t capture_lag = 2U * audio::capture_frames;
constexpr std::uint64_t history_reach = 8000; // PROTOCOL.md: at most 500 ms before the opener.
} // namespace

Status PlaybackTap::play(hal::Request request, hal::AudioBlock block,
                         hal::Receiver<hal::PlayedAudio> receiver) noexcept {
    auto hash = digest_;
    if (pool_.available(block.pcm.handle) && block.frames.value <= audio::playback_frames) {
        const auto &pcm = pool_.samples(block.pcm.handle);
        for (std::size_t i = 0; i < block.frames.value; ++i) {
            const auto sample = static_cast<std::uint16_t>(pcm[i]);
            hash = (hash ^ (sample & 0xffU)) * 1099511628211ULL;
            hash = (hash ^ (sample >> 8U)) * 1099511628211ULL;
        }
    }
    const auto status = port_.play(request, block, receiver);
    if (status == Status::ok) {
        digest_ = hash;
        samples_ += block.frames.value;
    }
    return status;
}

Media::Media(const hal::MonotonicClock &clock, audio::Input &input, audio::Output &output,
             hal::SampleDuration tail) noexcept
    : clock_(clock), output_(output), capture_(pool_, clock, input),
      playback_(pool_, clock, output), tap_(playback_, pool_),
      front_(vad_, {dsp::Source::native16}), history_(tail), tail_(tail.value) {}

std::uint64_t Media::consumed() const noexcept {
    const auto written = playback_.counts().host_frames;
    const auto waiting = output_.queued(false); // Negative after a device error.
    return waiting > 0 ? written - std::min(written, std::uint64_t(waiting)) : written;
}

bool Media::configure(const wire::Ack &profile) noexcept {
    close_upload();
    if (!idle()) {
        return false;
    }
    playout_.reset();
    codec_.reset();
    up_ms_ = profile.up;
    const opus::Meter &meter = *this;
    audio::PlaybackPool &pool = *this;
    codec_.emplace(storage_, clock_, meter,
                   opus::Profile{profile.up, profile.down, profile.max_payload});
    playout_.emplace(*codec_, profile.down, clock_, tap_, pool, first_playback_slot);
    stream_ = {};
    return true;
}

void Media::lend() noexcept {
    if (closing_) {
        return;
    }
    if (restart_ && capture_.state() == audio::State::idle) {
        // A failed device starts a new port clock. The skipped tick marks the discontinuity.
        restart_ = false;
        ++capture_generation_;
        capture_sequence_ = 0;
        capture_base_ = front_.next().value + audio::capture_frames;
    }
    for (std::uint16_t slot = 0; !restart_ && slot < lent_.size(); ++slot) {
        if (lent_[slot]) {
            continue;
        }
        const hal::Request request{{{capture_generation_}, capture_sequence_ + 1}, {{UINT64_MAX}}};
        const auto status =
            capture_.capture(request, {{1, slot}, audio::capture_frames * 2}, {16000},
                             {this, [](void *self, const hal::CapturedAudio &event) noexcept {
                                  static_cast<Media *>(self)->captured(event);
                              }});
        if (status != Status::ok) {
            restart_ = status != Status::busy || capture_.state() != audio::State::running;
            return;
        }
        ++capture_sequence_;
        lent_[slot] = true;
    }
}

void Media::captured(const hal::CapturedAudio &event) noexcept {
    const auto &transfer = event.transfer;
    lent_[transfer.buffer.slot] = false;
    if (transfer.result.status != Status::ok || event.frames.value != audio::capture_frames) {
        restart_ = true;
        return;
    }
    dsp::Block16 block{};
    std::copy_n(pool_.samples(transfer.buffer).begin(), block.size(), block.begin());
    dsp::Frame frame;
    if (front_.process({capture_base_ + event.first.value}, block, frame) == Status::ok) {
        [[maybe_unused]] const auto pushed =
            history_.push(frame.first, frame.speech, frame.discontinuity);
        MIKROBI_ENSURE(pushed == Status::ok);
    }
}

Status Media::poll() noexcept {
    // Stepped inputs deliver one tick per poll. Catch up after a late wake, within a bound.
    lend();
    for (int i = 0; i < 4; ++i) {
        const auto before = front_.next().value;
        capture_.poll();
        lend();
        if (front_.next().value == before) {
            break;
        }
    }
    if (!playout_) {
        playback_.poll();
        return Status::ok;
    }
    auto status = Status::ok;
    for (int i = 0; i < 4 && status == Status::ok; ++i) {
        const auto before = playback_.counts().host_frames;
        status = playout_->poll();
        if (playback_.counts().host_frames == before) {
            break;
        }
    }
    return audible_ ? status : Status::ok;
}

void Media::close() noexcept {
    closing_ = true;
    close_upload();
    capture_.cancel({capture_generation_});
    if (audible_) {
        mute(0, clock_.now().us);
    }
}

bool Media::closed() const noexcept {
    return closing_ && idle() && capture_.state() == audio::State::idle;
}

void Media::arm(std::uint64_t mark) noexcept {
    close_upload();
    resume_ = false;
    mark_ = mark;
}

void Media::arm_resume() noexcept {
    arm(heard());
    resume_ = playing_ != 0;
}

std::optional<wire::Count> Media::open() noexcept {
    if (!codec_ || uploading_) {
        return std::nullopt;
    }
    if (!resume_) {
        const auto now = heard();
        mark_ = std::max({mark_, clean_, now - std::min(now, history_reach)});
        if (audible_ || mark_ > now) {
            return std::nullopt;
        }
    }
    const auto generation = resume_ ? playing_ : generation_ + 1;
    const auto opening =
        resume_ ? history_.resume({generation}) : history_.wake({generation}, {mark_});
    if (opening.status == CaptureStatus::wait || opening.status == CaptureStatus::busy) {
        return std::nullopt;
    }
    if (!resume_) {
        generation_ = generation;
    }
    if (opening.status != CaptureStatus::ok || codec_->open(up, {generation}) != Status::ok) {
        // A capture gap took the beginning. Never splice: start over from now.
        history_.fence({generation});
        resume_ = false;
        mark_ = front_.next().value;
        return std::nullopt;
    }
    uploading_ = generation;
    position_ = opening.first.value;
    packets_ = samples_ = 0;
    filled_ = 0;
    end_.reset();
    return opening.pre_samples;
}

void Media::upload(wire::Count stream) noexcept { up_stream_ = stream; }

CaptureStatus Media::fill(unsigned frame) noexcept {
    while (filled_ < frame && !(end_ && position_ == *end_)) {
        audio::SpeechBlock block;
        const auto part = history_.read({uploading_}, block);
        if (part.status != CaptureStatus::ok) {
            return part.status;
        }
        const auto wanted = end_ ? *end_ - part.first.value : part.count;
        const auto count = std::min<std::size_t>(part.count, wanted);
        std::copy_n(block.begin(), count, speech_.data() + filled_);
        filled_ += count;
        position_ = part.first.value + count;
    }
    return filled_ ? CaptureStatus::ok : CaptureStatus::wait;
}

Status Media::encode_frame(unsigned frame, Upload &out) noexcept {
    const auto valid = static_cast<wire::Count>(std::min<std::size_t>(filled_, frame));
    opus::Capture pcm{};
    std::copy_n(speech_.begin(), valid, pcm.begin());
    std::copy(speech_.begin() + valid, speech_.begin() + static_cast<std::ptrdiff_t>(filled_),
              speech_.begin());
    filled_ -= valid;
    const hal::AudioBlock block{{{}, valid * 2}, {samples_}, {valid}, {16000}};
    auto status = codec_->upload({uploading_}, block, pcm);
    if (status == Status::ok) {
        status = codec_->step({UINT64_MAX}, coded_);
    }
    wire::HeaderBytes header{};
    if (status != Status::ok ||
        !wire::write_header({up_stream_, packets_, samples_, coded_.padded}, header)) {
        return status == Status::ok ? Status::invalid : status;
    }
    std::memcpy(out.bytes.data(), header.data(), header.size());
    std::memcpy(out.bytes.data() + header.size(), coded_.packet.data.data(), coded_.packet.bytes);
    out.size = header.size() + coded_.packet.bytes;
    ++packets_;
    samples_ += valid;
    return Status::ok;
}

CaptureStatus Media::encode(Upload &out) noexcept {
    if (!uploading_) {
        return CaptureStatus::stale;
    }
    const unsigned frame = 16 * up_ms_;
    const auto status = fill(frame);
    if (status != CaptureStatus::ok) {
        return status;
    }
    return encode_frame(frame, out) == Status::ok ? CaptureStatus::ok : CaptureStatus::invalid;
}

void Media::finish() noexcept {
    if (uploading_ && !end_) {
        end_ = front_.next().value;
        MIKROBI_ENSURE(*end_ >= position_);
    }
}

void Media::close_upload() noexcept {
    if (uploading_) {
        history_.fence({uploading_});
        codec_->cancel(up, {uploading_});
        uploading_ = 0;
        filled_ = 0;
        end_.reset();
    }
}

Status Media::begin(wire::Count stream) noexcept {
    MIKROBI_REQUIRE(playout_ && !uploading_);
    const hal::Generation generation{generation_ + 1};
    const auto status = playout_->begin({generation, stream});
    if (status != Status::ok) {
        return status;
    }
    generation_ = playing_ = generation.value;
    stream_ = {generation, stream};
    before_ = tap_.samples();
    audible_ = history_.playback(generation) == Status::ok;
    MIKROBI_ENSURE(audible_);
    return Status::ok;
}

Status Media::packet(const wire::Header &header, wire::Text payload) noexcept {
    opus::Packet packet;
    if (payload.size() > packet.data.size()) {
        return Status::invalid;
    }
    std::memcpy(packet.data.data(), payload.data(), payload.size());
    packet.bytes = static_cast<unsigned>(payload.size());
    return playout_->packet(stream_.generation, header, packet);
}

Status Media::end(wire::MediaEnd boundary) noexcept { return playout_->end(stream_, boundary); }

void Media::silent() noexcept {
    if (audible_) {
        audible_ = false;
        const auto silence = heard() + capture_lag;
        [[maybe_unused]] const auto status = history_.drain({playing_}, {silence});
        clean_ = silence + tail_;
        MIKROBI_ENSURE(status == Status::ok);
    }
}

std::optional<wire::Playout> Media::report() noexcept {
    const auto report = playout_ ? playout_->report() : std::nullopt;
    if (!report) {
        return std::nullopt;
    }
    if (report->counts.drained) {
        silent();
    }
    return report->counts;
}

Media::Muted Media::mute(wire::Count reported, std::uint64_t detected_us) noexcept {
    if (!playout_ || !stream_.id) {
        return {reported, true};
    }
    const auto status = playout_->cancel(stream_, {detected_us});
    const auto final_count = playout_->cancelled(stream_);
    // The host ports purge synchronously, so the count is final here.
    MIKROBI_ENSURE(final_count.has_value());
    silent();
    return {std::max(reported, final_count ? final_count->played : 0), status == Status::ok};
}

} // namespace mikrobi::app
