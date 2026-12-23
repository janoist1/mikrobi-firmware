#include "mikrobi/opus/codec.hpp"

#include "opus.h"

#include <algorithm>

namespace mikrobi::opus {
using hal::Generation;
using hal::Status;

namespace {
bool duration(unsigned ms) noexcept { return ms == 20 || ms == 40 || ms == 60; }

bool valid(const Profile &p) noexcept {
    return duration(p.up_ms) && duration(p.down_ms) && p.cap >= 512 && p.cap <= 1275 &&
           (p.application == Application::audio || p.application == Application::voip) &&
           p.bitrate >= 6000 && p.bitrate <= 128000 && p.complexity >= 3 && p.complexity <= 5;
}

bool inspect(const Packet &packet, const Profile &profile) noexcept {
    if (packet.bytes == 0 || packet.bytes > profile.cap) {
        return false;
    }
    const auto *data = packet.data.data();
    const auto bytes = static_cast<int>(packet.bytes);
    std::array<opus_int16, 48> sizes{};
    // Duration alone trusts the TOC even when an internal frame length is missing.
    return opus_packet_get_nb_channels(data) == 1 &&
           opus_packet_parse(data, bytes, nullptr, nullptr, sizes.data(), nullptr) > 0 &&
           opus_packet_get_nb_samples(data, bytes, 24000) == static_cast<int>(24 * profile.down_ms);
}
} // namespace

Codec::Codec(Storage &storage, const hal::MonotonicClock &clock, const Meter &meter,
             const Profile &profile) noexcept
    : storage_(storage), clock_(clock), meter_(meter), profile_(profile) {
    MIKROBI_REQUIRE(!storage.claimed_);
    storage_.claimed_ = true;
    check();
}

Codec::~Codec() {
    check();
    storage_.claimed_ = false;
}

Codec::Lane &Codec::lane(Direction direction) noexcept {
    MIKROBI_REQUIRE(direction == Direction::up || direction == Direction::down);
    return direction == Direction::up ? up_ : down_;
}

std::size_t Codec::depth(Direction direction) const noexcept {
    return direction == Direction::up ? up_.count : down_.count;
}

const Counters &Codec::counters(Direction direction) const noexcept {
    return direction == Direction::up ? up_.stats : down_.stats;
}

bool Codec::initialize(Direction direction) noexcept {
    if (direction == Direction::down) {
        auto *decoder = reinterpret_cast<OpusDecoder *>(storage_.decoder_);
        return static_cast<unsigned>(opus_decoder_get_size(1)) <= sizeof(storage_.decoder_) &&
               opus_decoder_init(decoder, 24000, 1) == OPUS_OK;
    }
    auto *encoder = reinterpret_cast<OpusEncoder *>(storage_.encoder_);
    const auto app =
        profile_.application == Application::audio ? OPUS_APPLICATION_AUDIO : OPUS_APPLICATION_VOIP;
    return static_cast<unsigned>(opus_encoder_get_size(1)) <= sizeof(storage_.encoder_) &&
           opus_encoder_init(encoder, 16000, 1, app) == OPUS_OK &&
           opus_encoder_ctl(encoder, OPUS_SET_BITRATE(profile_.bitrate)) == OPUS_OK &&
           opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(profile_.complexity)) == OPUS_OK &&
           opus_encoder_ctl(encoder, OPUS_SET_VBR(1)) == OPUS_OK &&
           opus_encoder_ctl(encoder, OPUS_SET_DTX(0)) == OPUS_OK &&
           opus_encoder_ctl(encoder, OPUS_SET_INBAND_FEC(0)) == OPUS_OK;
}

Status Codec::open(Direction direction, Generation generation) noexcept {
    if (!valid(profile_) || generation.value == 0) {
        return Status::invalid;
    }
    auto &current = lane(direction);
    if (generation.value <= current.generation.value) {
        return Status::stale;
    }
    cancel(direction, generation);
    if (!initialize(direction)) {
        ++current.stats.errors;
        return Status::unavailable;
    }
    current.active = true;
    MIKROBI_ENSURE(current.accepts(generation) && current.count == 0 && !current.sealed);
    check();
    return Status::ok;
}

void Codec::cancel(Direction direction, Generation through) noexcept {
    auto &current = lane(direction);
    if (through.value < current.generation.value) {
        return;
    }
    current.generation = through;
    current.active = false;
    current.sealed = false;
    current.head = current.count = 0;
    current.burst = 0;
    if (direction == Direction::down) {
        waiting_ = false;
        received_ = {};
    }
    MIKROBI_ENSURE(!current.active && current.count == 0);
    check();
}

Status Codec::fail(Direction direction) noexcept {
    auto &current = lane(direction);
    ++current.stats.errors;
    cancel(direction, current.generation);
    return Status::corrupt;
}

Status Codec::upload(Generation generation, const hal::AudioBlock &block,
                     const Capture &pcm) noexcept {
    if (!up_.accepts(generation)) {
        return Status::stale;
    }
    const auto samples = 16 * profile_.up_ms;
    if (up_.sealed || !block.valid_extent() || block.rate.hz != 16000 ||
        block.frames.value > samples || block.first.value > UINT32_MAX - block.frames.value) {
        return Status::invalid;
    }
    if (up_.count >= 80 / profile_.up_ms) {
        ++up_.stats.full;
        return Status::busy;
    }
    auto &queue = storage_.up_;
    auto &frame = queue[(up_.head + up_.count) % queue.size()];
    frame.queued = clock_.now();
    frame.first = block.first;
    frame.valid = block.frames;
    const auto count = static_cast<unsigned>(block.frames.value);
    std::copy_n(pcm.begin(), count, frame.pcm.begin());
    std::fill(frame.pcm.begin() + count, frame.pcm.begin() + samples, 0);
    up_.sealed = count < samples;
    ++up_.count;
    up_.stats.peak_depth = std::max(up_.stats.peak_depth, up_.count);
    MIKROBI_ENSURE(up_.count > 0 && up_.sealed == (count < samples));
    check();
    return Status::ok;
}

Status Codec::download(Generation generation, const Packet &packet, bool padded) noexcept {
    if (!down_.accepts(generation)) {
        return Status::stale;
    }
    const auto samples = 24 * profile_.down_ms;
    if (down_.sealed || !inspect(packet, profile_) || received_.value > UINT32_MAX - samples) {
        return fail(Direction::down);
    }
    if (down_.count >= 240 / profile_.down_ms) {
        ++down_.stats.full;
        return Status::busy;
    }
    auto &queue = storage_.down_;
    auto &frame = queue[(down_.head + down_.count) % queue.size()];
    frame.queued = clock_.now();
    frame.first = received_;
    frame.valid = {samples};
    frame.packet.bytes = packet.bytes;
    std::copy_n(packet.data.begin(), packet.bytes, frame.packet.data.begin());
    received_.value += samples;
    waiting_ = padded;
    down_.sealed = padded;
    ++down_.count;
    down_.stats.peak_depth = std::max(down_.stats.peak_depth, down_.count);
    MIKROBI_ENSURE(down_.count > 0 && waiting_ == padded);
    check();
    return Status::ok;
}

Status Codec::finish(Generation generation, hal::SamplePosition end) noexcept {
    if (!down_.accepts(generation)) {
        return Status::stale;
    }
    if (waiting_) {
        auto &queue = storage_.down_;
        auto &tail = queue[(down_.head + down_.count - 1) % queue.size()];
        if (end.value <= tail.first.value || end.value >= received_.value) {
            return fail(Direction::down);
        }
        tail.valid.value = end.value - tail.first.value;
        waiting_ = false;
        received_ = end;
    } else if (down_.sealed || end.value != received_.value) {
        return fail(Direction::down);
    }
    down_.sealed = true;
    MIKROBI_ENSURE(!waiting_ && received_.value == end.value);
    check();
    return Status::ok;
}

bool Codec::encode(Output &out) noexcept {
    MIKROBI_REQUIRE(up_.active && up_.count > 0);
    const auto &frame = storage_.up_[up_.head];
    const auto samples = 16 * profile_.up_ms;
    const int bytes = opus_encode(reinterpret_cast<OpusEncoder *>(storage_.encoder_),
                                  frame.pcm.data(), static_cast<int>(samples),
                                  out.packet.data.data(), static_cast<int>(profile_.cap));
    if (bytes <= 0 || static_cast<unsigned>(bytes) > profile_.cap) {
        return false;
    }
    out.packet.bytes = static_cast<unsigned>(bytes);
    out.padded = frame.valid.value < samples;
    up_.head = (up_.head + 1) % storage_.up_.size();
    return true;
}

bool Codec::decode(Output &out) noexcept {
    MIKROBI_REQUIRE(down_.active && down_.count > static_cast<unsigned>(waiting_));
    const auto &frame = storage_.down_[down_.head];
    const auto samples = 24 * profile_.down_ms;
    const int decoded = opus_decode(reinterpret_cast<OpusDecoder *>(storage_.decoder_),
                                    frame.packet.data.data(), static_cast<int>(frame.packet.bytes),
                                    out.pcm.data(), static_cast<int>(samples), 0);
    if (decoded != static_cast<int>(samples)) {
        return false;
    }
    out.padded = frame.valid.value < samples;
    down_.head = (down_.head + 1) % storage_.down_.size();
    return true;
}

void Codec::record(Lane &current, Usage before, std::uint64_t age, unsigned bytes) noexcept {
    const auto after = meter_.read();
    MIKROBI_REQUIRE(after.cpu_us >= before.cpu_us);
    const auto elapsed = after.cpu_us - before.cpu_us;
    auto &stats = current.stats;
    stats.cpu_us += elapsed;
    stats.max_cpu_us = std::max(stats.max_cpu_us, elapsed);
    stats.max_age_us = std::max(stats.max_age_us, age);
    stats.peak_stack_bytes = std::max(stats.peak_stack_bytes, after.stack_bytes);
    stats.peak_packet_bytes = std::max<std::uint32_t>(stats.peak_packet_bytes, bytes);
    stats.longest_burst = std::max(stats.longest_burst, ++current.burst);
    ++stats.packets;
}

Status Codec::step(hal::SampleDuration playable, Output &out) noexcept {
    check();
    out.valid = {};
    out.packet.bytes = 0;
    out.generation = {};
    const bool ready = down_.count > static_cast<unsigned>(waiting_);
    const bool play = ready && (playable.value < 960 || up_.count == 0);
    if (!play && up_.count == 0) {
        up_.burst = down_.burst = 0;
        return Status::unavailable;
    }
    auto &current = play ? down_ : up_;
    auto &other = play ? up_ : down_;
    other.burst = 0;
    const auto &next_down = storage_.down_[down_.head];
    const Storage::Frame &frame =
        play ? static_cast<const Storage::Frame &>(next_down) : storage_.up_[up_.head];
    const auto age = clock_.now().us - frame.queued.us;
    const auto before = meter_.read();
    out.direction = play ? Direction::down : Direction::up;
    if (!(play ? decode(out) : encode(out))) {
        return fail(out.direction);
    }
    record(current, before, age, play ? next_down.packet.bytes : out.packet.bytes);
    --current.count;
    out.first = frame.first;
    out.valid = frame.valid;
    out.generation = current.generation;
    MIKROBI_ENSURE(current.accepts(out.generation) && out.valid.value > 0);
    check();
    return Status::ok;
}

} // namespace mikrobi::opus
