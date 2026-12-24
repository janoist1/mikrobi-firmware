#include "mikrobi/app/voice_path.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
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
constexpr unsigned block_frames(dsp::Source source) noexcept {
    return source == dsp::Source::capture24 ? audio::playback_frames : audio::capture_frames;
}
constexpr std::uint64_t history_reach = audio::History::reach; // PROTOCOL.md: at most 500 ms.
constexpr std::uint64_t stream_samples = 16'000 * 30 - 4'800;  // PROTOCOL.md: 30 s, with reserve.
} // namespace

VoicePath::VoicePath(const hal::MonotonicClock &clock, Sound &sound, hal::SampleDuration tail,
                     diag::Recorder *recorder, wake::Queue *ears) noexcept
    : clock_(clock), sound_(sound), marker_(recorder),
      front_(vad_, {sound.source(), dsp::Mode::speech, sound.gain_q8()}), ears_(ears),
      history_(tail), cues_(sound.playback(), sound, first_playback_slot), tail_(tail.value) {}

bool VoicePath::configure(const Format &format) noexcept {
    close_upload();
    end_cue();
    if (audible_) {
        mute(0, clock_.now().us); // The session is gone, and its own mute never got here.
    }
    if (!sound_.idle()) {
        return false;
    }
    playout_.reset();
    codec_.reset();
    up_ms_ = format.up_ms;
    const opus::Meter &meter = *this;
    codec_.emplace(storage_, clock_, meter,
                   opus::Profile{format.up_ms, format.down_ms, format.max_payload});
    playout_.emplace(*codec_, format.down_ms, clock_, sound_.playback(), sound_,
                     first_playback_slot);
    stream_ = {};
    return true;
}

void VoicePath::lend() noexcept {
    if (closing_) {
        return;
    }
    const unsigned frames = block_frames(sound_.source());
    if (restart_ && sound_.capture_idle()) {
        // A failed device starts a new port clock. The skipped tick marks the discontinuity.
        restart_ = false;
        ++capture_generation_;
        capture_sequence_ = 0;
        capture_base_ = (front_.next().value / audio::capture_frames + 1) * frames;
    }
    for (std::uint16_t slot = 0; !restart_ && slot < lent_.size(); ++slot) {
        if (lent_[slot]) {
            continue;
        }
        const hal::Request request{{{capture_generation_}, capture_sequence_ + 1}, {{UINT64_MAX}}};
        const auto status = sound_.capture().capture(
            request, {{1, slot}, frames * 2}, {frames * 100},
            {this, [](void *self, const hal::CapturedAudio &event) noexcept {
                 static_cast<VoicePath *>(self)->captured(event);
             }});
        if (status != Status::ok) {
            restart_ = status != Status::busy || !sound_.capturing();
            return;
        }
        ++capture_sequence_;
        lent_[slot] = true;
    }
}

void VoicePath::captured(const hal::CapturedAudio &event) noexcept {
    const auto &transfer = event.transfer;
    lent_[transfer.buffer.slot] = false;
    if (transfer.result.status != Status::ok ||
        event.frames.value != block_frames(sound_.source())) {
        restart_ = true;
        return;
    }
    dsp::Frame frame;
    if (listen({capture_base_ + event.first.value}, transfer.buffer, frame) == Status::ok) {
        mark_speech(frame.voiced);
        if (ears_ != nullptr && !uploading_ && !audible_ && !cueing_ &&
            frame.first.value >= clean_) {
            ears_->push(frame.first.value, frame.wake);
        }
        [[maybe_unused]] const auto pushed =
            history_.push(frame.first, frame.speech, frame.discontinuity);
        MIKROBI_ENSURE(pushed == Status::ok);
    }
}

Status VoicePath::listen(hal::SamplePosition first, hal::BufferHandle slot,
                         dsp::Frame &out) noexcept {
    const auto &pcm = sound_.samples(slot);
    if (sound_.source() == dsp::Source::capture24) {
        return front_.process(first, pcm, out);
    }
    dsp::Block16 block{};
    std::copy_n(pcm.begin(), block.size(), block.begin());
    return front_.process(first, block, out);
}

void VoicePath::mark(diag::Event event) noexcept { marker_.mark(event, clock_.now()); }

// The local detector only measures here. The server decides where speech ends.
void VoicePath::mark_speech(bool voiced) noexcept {
    if (voiced != voiced_ && (voiced_ || uploading_ != 0)) {
        voiced_ = voiced;
        mark(voiced ? diag::Event::vad_started : diag::Event::vad_ended);
    }
}

Status VoicePath::poll() noexcept {
    // Stepped inputs deliver one tick per poll. Catch up after a late wake, within a bound.
    lend();
    for (int i = 0; i < 4; ++i) {
        const auto before = front_.next().value;
        sound_.capture().poll();
        lend();
        if (front_.next().value == before) {
            break;
        }
    }
    if (cueing_) {
        cues_.poll();
        if (!cues_.busy()) {
            end_cue();
        }
    }
    if (!playout_) {
        sound_.playback().poll();
        return Status::ok;
    }
    auto status = Status::ok;
    for (int i = 0; i < 4 && status == Status::ok; ++i) {
        const auto before = sound_.written();
        status = playout_->poll();
        if (sound_.written() == before) {
            break;
        }
    }
    if (audible_ && sounding()) {
        mark(diag::Event::first_pcm_submitted);
        if (sound_.consumed() != unheard_) { // On the board after the whole first block.
            mark(diag::Event::tx_progress);
        }
    }
    return audible_ ? status : Status::ok;
}

void VoicePath::close() noexcept {
    closing_ = true;
    close_upload();
    end_cue();
    sound_.capture().cancel({capture_generation_});
    if (audible_) {
        mute(0, clock_.now().us);
    }
}

bool VoicePath::closed() const noexcept {
    return closing_ && sound_.idle() && sound_.capture_idle();
}

void VoicePath::arm(std::uint64_t speech) noexcept {
    close_upload();
    end_cue(); // It would only cost more of the beginning.
    resume_ = false;
    mark_ = speech;
}

void VoicePath::arm_resume() noexcept {
    arm(heard());
    resume_ = playing_ != 0;
}

std::optional<wire::Count> VoicePath::open() noexcept {
    if (!codec_ || uploading_) {
        return std::nullopt;
    }
    if (!resume_) {
        const auto now = heard();
        mark_ = std::max({mark_, clean_, now - std::min(now, history_reach)});
        if (audible_ || cueing_ || mark_ > now) {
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
    peak_ = clips_ = 0;
    energy_ = 0;
    filled_ = 0;
    end_.reset();
    return opening.pre_samples;
}

void VoicePath::upload(wire::Count stream) noexcept { up_stream_ = stream; }

CaptureStatus VoicePath::fill(unsigned frame) noexcept {
    while (filled_ < frame && !(end_ && position_ == *end_)) {
        audio::SpeechBlock block;
        const auto part = history_.read({uploading_}, block);
        if (part.status != CaptureStatus::ok) {
            return part.status;
        }
        const auto wanted = end_ ? *end_ - part.first.value : part.count;
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(part.count, wanted));
        std::copy_n(block.begin(), count, speech_.data() + filled_);
        filled_ += count;
        position_ = part.first.value + count;
    }
    return filled_ ? CaptureStatus::ok : CaptureStatus::wait;
}

void VoicePath::measure(const std::int16_t *speech, wire::Count count) noexcept {
    for (wire::Count i = 0; i < count; ++i) {
        const auto size = static_cast<std::uint32_t>(std::abs(std::int32_t{speech[i]}));
        peak_ = std::max(peak_, size);
        clips_ += size >= INT16_MAX ? 1U : 0U;
        energy_ += std::uint64_t{size} * size;
    }
}

Level VoicePath::level() const noexcept {
    const auto mean = samples_ ? static_cast<float>(energy_ / samples_) : 0.0F;
    return {peak_, static_cast<std::uint32_t>(std::lround(std::sqrt(mean))), clips_};
}

Status VoicePath::encode_frame(unsigned frame, Upload &out) noexcept {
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
    measure(pcm.data(), valid);
    ++packets_;
    samples_ += valid;
    mark(diag::Event::first_encode_ready);
    return Status::ok;
}

CaptureStatus VoicePath::encode(Upload &out) noexcept {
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

void VoicePath::finish() noexcept {
    if (uploading_ && !end_) {
        // What still waits may be longer than what the stream may still take.
        const auto taken = samples_ + filled_;
        const auto room = stream_samples - std::min<std::uint64_t>(taken, stream_samples);
        end_ = std::min(front_.next().value, position_ + room);
        MIKROBI_ENSURE(*end_ >= position_);
    }
}

void VoicePath::close_upload() noexcept {
    if (uploading_) {
        history_.fence({uploading_});
        codec_->cancel(up, {uploading_});
        uploading_ = 0;
        filled_ = 0;
        end_.reset();
    }
}

Status VoicePath::begin(wire::Count stream) noexcept {
    MIKROBI_REQUIRE(playout_ && !uploading_);
    end_cue(); // An answer never waits for it.
    const hal::Generation generation{generation_ + 1};
    const auto status = playout_->begin({generation, stream});
    if (status != Status::ok) {
        return status;
    }
    generation_ = playing_ = generation.value;
    stream_ = {generation, stream};
    before_ = sound_.accepted();
    unheard_ = sound_.consumed();
    audible_ = history_.playback(generation) == Status::ok;
    MIKROBI_ENSURE(audible_);
    return Status::ok;
}

Status VoicePath::packet(const wire::Header &header, wire::Text payload) noexcept {
    opus::Packet packet;
    if (payload.size() > packet.data.size()) {
        return Status::invalid;
    }
    std::memcpy(packet.data.data(), payload.data(), payload.size());
    packet.bytes = static_cast<unsigned>(payload.size());
    return playout_->packet(stream_.generation, header, packet);
}

Status VoicePath::end(wire::MediaEnd boundary) noexcept { return playout_->end(stream_, boundary); }

void VoicePath::silent() noexcept {
    if (audible_) {
        audible_ = false;
        quiet();
    }
}

// From now on nothing sounds. The capture is clean after the tail.
void VoicePath::quiet() noexcept {
    const auto silence = heard() + capture_lag;
    [[maybe_unused]] const auto status = history_.drain({playing_}, {silence});
    clean_ = silence + tail_;
    MIKROBI_ENSURE(status == Status::ok);
}

void VoicePath::cue(cues::Cue what) noexcept {
    end_cue();
    const hal::Generation generation{generation_ + 1};
    if (closing_ || uploading_ || audible_ || !sound_.idle() ||
        history_.playback(generation) != Status::ok) {
        return;
    }
    generation_ = playing_ = generation.value;
    cueing_ = true;
    cues_.start(what, generation);
}

void VoicePath::end_cue() noexcept {
    if (cueing_) {
        cues_.stop();
        cueing_ = false;
        quiet();
    }
}

bool VoicePath::tune(std::uint16_t gain_q8, hal::SampleDuration tail) noexcept {
    if (uploading_ || audible_ || cueing_) {
        return false;
    }
    if (gain_q8 != front_.gain_q8()) {
        front_.set_gain(gain_q8);
        // The history before has the old one. If the tail is over, listening on cannot begin there.
        if (const auto now = heard(); now > clean_) {
            clean_ = now;
            playing_ = 0;
        }
    }
    history_.set_tail(tail);
    tail_ = tail.value;
    return true;
}

std::optional<wire::Playout> VoicePath::report() noexcept {
    const auto report = playout_ ? playout_->report() : std::nullopt;
    if (!report) {
        return std::nullopt;
    }
    if (report->counts.drained) {
        mark(diag::Event::playback_drained);
        silent();
    }
    return report->counts;
}

VoicePath::Muted VoicePath::mute(wire::Count reported, std::uint64_t detected_us) noexcept {
    if (!playout_ || !stream_.id) {
        return {reported, true};
    }
    const auto status = playout_->cancel(stream_, {detected_us});
    const auto final_count = playout_->cancelled(stream_);
    // Both kinds of ports purge synchronously, so the count is final here.
    MIKROBI_ENSURE(final_count.has_value());
    silent();
    return {std::max(reported, final_count ? final_count->played : 0), status == Status::ok};
}

} // namespace mikrobi::app
