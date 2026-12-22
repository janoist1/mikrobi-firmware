#pragma once

#include "mikrobi/wire/event.hpp"

namespace mikrobi::wire {
inline constexpr std::size_t header_bytes = 16;
inline constexpr Count cap_min = 512, cap_max = 1275;
struct Header {
    Count stream{}, seq{}, sample{};
    bool final{};
};
using HeaderBytes = std::array<std::uint8_t, header_bytes>;
// Decode only the fixed fields. Stream lookup precedes payload and sequence checks.
Status read_header(Text bytes, Header &header) noexcept;
bool write_header(Header header, HeaderBytes &bytes) noexcept;
bool opus_duration(Text payload, Count ms) noexcept;
struct Frame {
    Header header;
    Count duration_ms{}, samples{}, end{};
};
struct Boundary {
    Count packets{}, samples{}, trimmed{};
};

// One owner per negotiated socket. Apply local sends at commit and remote
// messages at receipt, after checking sid and turn phase. A gap fences immediately.
// On fatal status the caller ends the socket. Only reset for a new sid.
// Invariant: at most one live stream, always the newest of its parity.
// A padded packet counts once but contributes no samples until a valid end.
// No borrowed payload or control data survives a call.
class Streams {
  public:
    explicit Streams(Sender local) noexcept : local_(local) {}
    // Install only a confirmed profile. A failed reset disables media.
    bool reset(const Ack &profile) noexcept;
    // FW-020 authorizes the exceptional FEN-5 crossing. It burns just the ID.
    Status open(Sender direction, Count turn, Count stream, Count pre_samples = 0,
                bool manual = false, bool crossed = false) noexcept;
    Status lookup(Sender direction, Count stream) const noexcept;
    Status packet(Sender direction, Text bytes, Frame &out) noexcept;
    // What packet() would answer, without any effect.
    Status check_packet(Sender direction, Text bytes, Header &header) const noexcept;
    // A device must preflight silence before sending. At capacity, send
    // ordinary Opus instead. A server needs no history of remote silence.
    Status check_silence(Count turn, Count stream, Silence span) const noexcept;
    Status silence(Count turn, Count stream, Silence span) noexcept;
    Status close(Sender from, Count turn, Count stream, const ListenClose &close) noexcept;
    Status end(Count turn, Count stream, MediaEnd end) noexcept;
    Status playout(Count turn, Count stream, Playout report) noexcept;
    bool valid_report(Count turn, Cancelled report, bool crossed) const noexcept;
    void fence() noexcept;
    Boundary boundary(Sender direction) const noexcept;
    Count high(Sender direction) const noexcept;

  private:
    friend struct StreamFixture;
    struct Track {
        Count turn{}, id{}, packets{}, samples{}, trimmed{};
        bool live{}, padded{};
    };
    struct CloseRecord {
        Count packets{}, samples{};
        Text reason;
    };
    struct Playback {
        Count turn{}, id{}, played{}, limit{};
        bool reported{};
    };
    struct Prefix {
        Count packets{}, samples{};
    };
    bool reachable(Count packets, Count samples) const noexcept;
    bool extends(Count packets, Count samples) const noexcept;
    Status gap() noexcept;
    bool exclusive() const noexcept;
    Sender local_;
    Count up_ms_{}, down_ms_{}, cap_{};
    bool suppression_{};
    Track up_, down_;
    Count pre_{};
    bool manual_{}, draining_{}, upload_fenced_{};
    CloseRecord device_close_, server_close_;
    Boundary accepted_;
    std::array<Prefix, 64> pauses_{};
    std::size_t pause_count_{};
    Playback prior_, current_;
    Playout last_report_;
    std::array<char, header_bytes + cap_max> last_{};
    std::size_t last_size_{};
};
} // namespace mikrobi::wire
