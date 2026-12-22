#include "mikrobi/contract/contract.hpp"
#include "mikrobi/wire/streams.hpp"

#include <algorithm>
#include <cstring>

namespace mikrobi::wire {
namespace {
constexpr Sender up = Sender::device;
constexpr Status ok = Status::accept, bad = Status::invalid_control;
bool duration(Count ms) { return ms == 20 || ms == 40 || ms == 60; }
Count byte(char c) { return static_cast<unsigned char>(c); }
Count read32(Text bytes, std::size_t offset) {
    Count v = 0;
    for (std::size_t i = 0; i < 4; i++) {
        v = (v << 8) | byte(bytes[offset + i]);
    }
    return v;
}
void put32(HeaderBytes &b, std::size_t offset, Count value) {
    for (std::size_t i = 4; i > 0; --i) {
        b[offset + i - 1] = static_cast<std::uint8_t>(value);
        value >>= 8;
    }
}
// RFC 6716 section 3.2. Length bytes precede all VBR data.
// Account for each described frame at the tail, leaving the last frame implicit.
bool variable(Text data, Count frames) {
    for (Count i = 1; i < frames; ++i) {
        if (data.empty()) {
            return false;
        }
        Count length = byte(data.front());
        data.remove_prefix(1);
        if (length >= 252) {
            if (data.empty()) {
                return false;
            }
            length += 4 * byte(data.front());
            data.remove_prefix(1);
        }
        if (length > data.size()) {
            return false;
        }
        data.remove_suffix(length);
    }
    return true;
}
bool strip_padding(Text &data) {
    Count n = 255;
    while (n == 255) {
        if (data.empty()) {
            return false;
        }
        n = byte(data.front());
        data.remove_prefix(1);
        const auto skip = n == 255 ? 254 : n;
        if (skip > data.size()) {
            return false;
        }
        data.remove_suffix(skip);
    }
    return true;
}
Count frame_tenths(Count config) {
    constexpr Count silk[] = {100, 200, 400, 600};
    if (config < 12) {
        return silk[config % 4];
    }
    if (config < 16) {
        return 100U << (config % 2);
    }
    return 25U << (config % 4);
}
} // namespace

Status read_header(Text bytes, Header &h) noexcept {
    if (bytes.size() < header_bytes || bytes[0] != 1 || byte(bytes[1]) > 1 || bytes[2] != 0 ||
        bytes[3] != 0) {
        return Status::invalid_media;
    }
    h = {read32(bytes, 4), read32(bytes, 8), read32(bytes, 12), bytes[1] != 0};
    return ok;
}
bool write_header(Header h, HeaderBytes &b) noexcept {
    if (!h.stream || h.seq == UINT32_MAX) {
        return false;
    }
    b = {1, static_cast<std::uint8_t>(h.final)};
    put32(b, 4, h.stream);
    put32(b, 8, h.seq);
    put32(b, 12, h.sample);
    return true;
}

bool opus_duration(Text data, Count ms) noexcept {
    if (data.empty() || data.size() > cap_max || !duration(ms)) {
        return false;
    }
    const Count toc = byte(data.front());
    data.remove_prefix(1);
    if (toc & 4U) {
        return false;
    }
    const Count code = toc & 3U;
    Count frames = code == 0 ? 1 : 2;
    bool vbr = code == 2;
    if (code == 3) {
        if (data.empty()) {
            return false;
        }
        const Count control = byte(data.front());
        data.remove_prefix(1);
        frames = control & 63U;
        vbr = (control & 128U) != 0;
        if (!frames || frames > 48 || ((control & 64U) && !strip_padding(data))) {
            return false;
        }
    }
    if (frame_tenths(toc >> 3) * frames != 10 * ms) {
        return false;
    }
    return vbr ? variable(data, frames) : data.size() % frames == 0;
}

bool Streams::exclusive() const noexcept {
    return !(up_.live && (down_.live || draining_)) && !(down_.live && draining_) &&
           (!up_.id || up_.id % 2 == 1) && down_.id % 2 == 0 && pause_count_ <= pauses_.size();
}
bool Streams::reset(const Ack &p) noexcept {
    fence();
    cap_ = 0;
    if (!duration(p.up) || !duration(p.down) || p.max_payload < cap_min ||
        p.max_payload > cap_max || p.caps.contains("overlap")) {
        return false;
    }
    up_ms_ = p.up;
    down_ms_ = p.down;
    cap_ = p.max_payload;
    suppression_ = p.caps.contains("silence");
    up_ = {};
    down_ = {};
    current_ = {};
    prior_ = {};
    device_close_ = {};
    server_close_ = {};
    pause_count_ = 0;
    MIKROBI_ENSURE(exclusive() && !up_.id && !down_.id);
    return true;
}

Count Streams::high(Sender direction) const noexcept { return direction == up ? up_.id : down_.id; }
Status Streams::open(Sender direction, Count turn, Count stream, Count pre, bool manual,
                     bool crossed) noexcept {
    MIKROBI_INVARIANT(exclusive());
    auto &track = direction == up ? up_ : down_;
    if (!cap_ || !turn || up_.live || down_.live || draining_ || pre > 8000 ||
        (direction != up && (pre || manual)) || track.id > UINT32_MAX - 2) {
        return bad;
    }
    const Count next = track.id ? track.id + 2 : (direction == up ? 1 : 2);
    if (stream != next) {
        return bad;
    }
    track = {turn, stream, 0, 0, 0, !crossed, false};
    last_size_ = 0;
    if (direction == up) {
        upload_fenced_ = crossed;
        pre_ = pre;
        manual_ = manual;
        pause_count_ = 0;
        device_close_ = {};
        server_close_ = {};
    } else if (!crossed) {
        prior_ = current_;
        current_ = {turn, stream, 0, 0, false};
        last_report_ = {};
    }
    MIKROBI_ENSURE(exclusive() && high(direction) == stream);
    return crossed ? Status::discard : ok;
}
Status Streams::lookup(Sender direction, Count stream) const noexcept {
    const auto &track = direction == up ? up_ : down_;
    if (!stream || stream > track.id || stream % 2 != (direction == up ? 1U : 0U)) {
        return bad;
    }
    return track.live && track.id == stream ? ok : Status::discard;
}
void Streams::fence() noexcept {
    upload_fenced_ = true;
    up_.live = false;
    down_.live = false;
    draining_ = false;
    last_size_ = 0;
    MIKROBI_ENSURE(exclusive() && !up_.live && !down_.live);
}
Status Streams::gap() noexcept {
    fence();
    return Status::media_gap;
}

Status Streams::check_packet(Sender direction, Text bytes, Header &h) const noexcept {
    MIKROBI_INVARIANT(exclusive());
    if (!cap_) {
        return bad;
    }
    if (bytes.size() > header_bytes + cap_) {
        return Status::too_large;
    }
    if (read_header(bytes, h) != ok) {
        return Status::invalid_media;
    }
    const auto target = lookup(direction, h.stream);
    if (target != ok) {
        return target == bad ? Status::invalid_media : target;
    }
    const Count ms = direction == up ? up_ms_ : down_ms_;
    if (!opus_duration(bytes.substr(header_bytes), ms)) {
        return Status::invalid_media;
    }
    if (bytes == Text(last_.data(), last_size_)) {
        return Status::discard;
    }
    const auto &track = direction == up ? up_ : down_;
    if (track.padded) {
        return Status::invalid_media;
    }
    const Count samples = ms * (direction == up ? 16U : 24U);
    if (h.seq != track.packets || h.sample != track.samples || h.seq == UINT32_MAX ||
        h.sample > UINT32_MAX - samples) {
        return Status::media_gap;
    }
    return ok;
}

Status Streams::packet(Sender direction, Text bytes, Frame &out) noexcept {
    Header h;
    const auto result = check_packet(direction, bytes, h);
    if (result != ok) {
        return result == Status::media_gap ? gap() : result;
    }
    auto &track = direction == up ? up_ : down_;
    const Count ms = direction == up ? up_ms_ : down_ms_;
    const Count samples = ms * (direction == up ? 16U : 24U);
    out = {h, ms, samples, h.sample + samples};
    track.packets++;
    track.padded = h.final;
    if (!h.final) {
        track.samples = out.end;
    }
    if (direction != up) {
        current_.limit = track.samples;
    }
    MIKROBI_REQUIRE(bytes.size() <= last_.size());
    std::memcpy(last_.data(), bytes.data(), bytes.size());
    last_size_ = bytes.size();
    MIKROBI_ENSURE(track.packets == h.seq + 1 && track.samples == (h.final ? h.sample : out.end));
    return ok;
}

Status Streams::check_silence(Count turn, Count stream, Silence span) const noexcept {
    if (!suppression_) {
        return bad;
    }
    const auto target = lookup(up, stream);
    if (target != ok) {
        return target;
    }
    if (turn != up_.turn || up_.padded || !span.samples || span.samples > 4800 ||
        span.samples % (16 * up_ms_) || up_.samples < pre_) {
        return bad;
    }
    if (span.sample != up_.samples || span.sample > UINT32_MAX - span.samples) {
        return Status::media_gap;
    }
    if (local_ == up && pause_count_ == pauses_.size()) {
        return Status::capacity;
    }
    return ok;
}
Status Streams::silence(Count turn, Count stream, Silence span) noexcept {
    auto result = check_silence(turn, stream, span);
    if (result != ok) {
        return result == Status::media_gap ? gap() : result;
    }
    up_.samples += span.samples;
    if (local_ == up) {
        pauses_[pause_count_++] = {up_.packets, up_.samples};
    }
    MIKROBI_ENSURE(exclusive() && up_.samples == span.sample + span.samples);
    return ok;
}

Boundary Streams::boundary(Sender direction) const noexcept {
    if (direction == up && !server_close_.reason.empty()) {
        return accepted_;
    }
    const auto &t = direction == up ? up_ : down_;
    return {t.packets, t.samples, t.trimmed};
}
// CLO-2. Between successive silence commits the only reachable prefixes
// are complete packets. The interior of a multi-frame silence is unreachable.
bool Streams::reachable(Count packets, Count samples) const noexcept {
    if (packets > up_.packets - static_cast<Count>(up_.padded)) {
        return false;
    }
    if (local_ != up) {
        return packets == up_.packets - static_cast<Count>(up_.padded) && samples == up_.samples;
    }
    Prefix first{};
    for (std::size_t i = 0; i <= pause_count_; ++i) {
        if (first.packets > packets) {
            return false;
        }
        if ((i == pause_count_ || packets <= pauses_[i].packets) &&
            first.samples + Clock(packets - first.packets) * 16 * up_ms_ == samples) {
            return true;
        }
        if (i < pause_count_) {
            first = pauses_[i];
        }
    }
    return false;
}
// CLO-3. S has fenced its input, so it checks whether the peer could
// extend that prefix with whole frames, negotiated silence and one tail.
bool Streams::extends(Count packets, Count samples) const noexcept {
    const Count n = 16 * up_ms_;
    if (samples < pre_ || packets < up_.packets || samples < up_.samples) {
        return false;
    }
    if (up_.padded) {
        return packets == up_.packets && samples > up_.samples && samples - up_.samples < n;
    }
    const Count extra = samples - up_.samples, count = packets - up_.packets;
    const Count tail = extra % n != 0 ? 1 : 0;
    if (count < tail) {
        return false;
    }
    const auto whole = count - tail;
    if (extra / n == whole) {
        return true;
    }
    return suppression_ && extra / n > whole && up_.samples + Clock(whole) * n >= pre_;
}

Status Streams::close(Sender from, Count turn, Count stream, const ListenClose &c) noexcept {
    if (!turn || turn != up_.turn || !stream || stream != up_.id) {
        return bad;
    }
    if (upload_fenced_) {
        return Status::discard;
    }
    auto &record = from == up ? device_close_ : server_close_;
    if (!record.reason.empty()) {
        return record.reason == c.reason && record.packets == c.packets &&
                       record.samples == c.samples
                   ? Status::discard
                   : bad;
    }
    Text reason;
    if (from == up) {
        if ((c.reason != "stop" && c.reason != "limit") || !extends(c.packets, c.samples) ||
            (up_.live && (c.packets != up_.packets || (!up_.padded && c.samples != up_.samples)))) {
            return bad;
        }
        reason = c.reason == "stop" ? "stop" : "limit";
        if (up_.live && up_.padded) {
            up_.trimmed = up_.samples + 16 * up_ms_ - c.samples;
            up_.samples = c.samples;
        }
    } else {
        if ((c.reason != "timeout" && (manual_ || c.reason != "endpoint")) ||
            !reachable(c.packets, c.samples)) {
            return bad;
        }
        reason = c.reason == "timeout" ? "timeout" : "endpoint";
        accepted_ = {c.packets, c.samples, 0};
    }
    const bool crossed = from == up && !up_.live;
    record = {c.packets, c.samples, reason};
    up_.live = false;
    MIKROBI_ENSURE(exclusive() && lookup(up, stream) == Status::discard);
    return crossed ? Status::discard : ok;
}

Status Streams::end(Count turn, Count stream, MediaEnd e) noexcept {
    auto result = lookup(Sender::server, stream);
    if (result != ok) {
        return result;
    }
    if (turn != down_.turn || e.packets != down_.packets) {
        return bad;
    }
    if (down_.padded) {
        const Count full = down_.samples + 24 * down_ms_;
        if (e.samples <= down_.samples || e.samples >= full) {
            return bad;
        }
        down_.trimmed = full - e.samples;
    } else if (e.samples != down_.samples) {
        return bad;
    }
    down_.samples = e.samples;
    current_.limit = e.samples;
    down_.live = false;
    draining_ = true;
    MIKROBI_ENSURE(exclusive() && down_.samples == e.samples);
    return ok;
}

Status Streams::playout(Count turn, Count stream, Playout p) noexcept {
    if (!stream || stream % 2 || stream > down_.id) {
        return bad;
    }
    if (stream < down_.id || (!down_.live && !draining_)) {
        return Status::discard;
    }
    if (turn != down_.turn || p.accepted > down_.packets || p.accepted < last_report_.accepted ||
        p.played < last_report_.played || p.underruns < last_report_.underruns) {
        return bad;
    }
    const Clock whole = Clock(p.accepted) * 24 * down_ms_;
    if (p.played > std::min<Clock>(whole, down_.samples) || p.queued_ms > (whole - p.played) / 24) {
        return bad;
    }
    if (p.drained) {
        if (!draining_ || p.accepted != down_.packets || p.played != down_.samples || p.queued_ms) {
            return bad;
        }
        draining_ = false;
    }
    current_.reported = true;
    current_.played = p.played;
    last_report_ = p;
    MIKROBI_ENSURE(current_.played <= current_.limit);
    return ok;
}
bool Streams::valid_report(Count turn, Cancelled report, bool crossed) const noexcept {
    const auto matches = [&](const Playback &p) {
        if (p.turn != turn) {
            return !report.playback_stream && !report.played;
        }
        return p.id == report.playback_stream && report.played >= p.played &&
               report.played <= p.limit;
    };
    return matches(current_) || (crossed && !current_.reported && matches(prior_));
}
} // namespace mikrobi::wire
