#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <variant>

namespace mikrobi::wire {
using Text = std::string_view;
using Count = std::uint32_t;
using Clock = std::uint64_t;
inline constexpr Text schema_digest =
    "5da8255984d1b8958cba6cad7c2756659f00225efa37668fb795c3a41858f7f0";
inline constexpr std::size_t text_limit = 8192;
enum class Sender { device, server };
enum class Status {
    accept,
    discard,
    media_gap,
    invalid_control,
    invalid_media,
    invalid_utf8,
    unsupported_profile,
    policy,
    too_large,
    capacity
};
int close_code(Status status) noexcept;

template <class T, std::size_t N> struct List {
    std::array<T, N> items{};
    std::size_t size{};
    bool contains(const T &item) const noexcept {
        for (std::size_t i = 0; i < size && i < N; ++i) {
            if (items[i] == item) {
                return true;
            }
        }
        return false;
    }
};
using Names = List<Text, 64>;
using Durations = List<Count, 3>;
struct JobRef {
    Text id;
    Count revision{};
};
struct Resume {
    Text sid;
    Count turn{};
    List<JobRef, 16> jobs;
};
struct Hello {
    Text board, build;
    Count minor{}, max_payload{512};
    Durations up{{20, 60}, 2}, down{{20, 60}, 2};
    Names caps{{"half_duplex", "cancel", "playout"}, 3};
    std::optional<Resume> resume;
};
struct Ack {
    Count minor{}, max_payload{}, up{}, down{};
    Names caps;
    Text resume_state;
    Clock utc_ms{};
};
struct Error {
    Text code;
    bool fatal{};
    std::optional<Count> retry_ms;
};
struct Goodbye {
    Text reason;
};
struct WakeEvent {
    Text source;
    bool greeting{};
};
struct ListenOpen {
    Text origin, mode;
    Count pre_samples{};
};
struct SpeechStart {
    Count sample{};
};
struct SpeechProgress {
    Count sample{};
    bool voiced{};
};
struct SpeechEnd {
    Count sample{};
};
struct Silence {
    Count sample{}, samples{};
};
struct ListenClose {
    Text reason;
    Count packets{}, samples{};
};
struct Transcript {
    Text text;
    bool final{};
};
struct ReplyBegin {
    Text kind;
};
struct MediaBegin {
    Text role;
};
struct Cue {
    Count sample{};
    Text emotion;
    std::optional<Text> caption;
};
struct MediaEnd {
    Count packets{}, samples{};
};
struct Playout {
    Count accepted{}, played{}, queued_ms{}, underruns{};
    bool drained{};
};
struct TurnEnd {
    Text outcome, next;
};
struct Cancel {
    Text reason;
};
struct Cancelled {
    Count playback_stream{}, played{};
};
struct Capabilities {
    Count revision{};
    Names tools;
};
// Opaque service objects keep their original, validated JSON for their feature owner.
struct Object {
    Text json;
};
struct Call {
    Text id, name;
    Object args;
    Count ttl_ms{};
};
struct Result {
    Text id, status;
    std::optional<Object> data;
};
struct Job {
    Text id, state;
    Count revision{}, progress{};
    std::optional<Text> reason;
};
struct JobAck {
    Text id;
    Count revision{};
};
struct Notify {
    Text kind, ref;
    Object args;
};
struct Health {
    Clock uptime_ms{};
    Object counters;
};
struct Timing {
    Object marks;
};

using Body =
    std::variant<std::monostate, Hello, Ack, Error, Goodbye, WakeEvent, ListenOpen, SpeechStart,
                 SpeechProgress, SpeechEnd, Silence, ListenClose, Transcript, ReplyBegin,
                 MediaBegin, Cue, MediaEnd, Playout, TurnEnd, Cancel, Cancelled, Capabilities, Call,
                 Result, Job, JobAck, Notify, Health, Timing>;
// Absent envelope IDs are zero. Only declared members reach a consumer.
struct Event {
    Text sid;
    Count turn{}, stream{};
    Body body;
};

// Empty sid denotes negotiation. Hello requires an independently admitted board.
// Supply context from stable session storage, never the scratch used for this read.
// Only while awaiting the first client confirmation can D refuse an ack without sid.
struct Context {
    Text board, sid;
    const Names *caps{};
    bool awaiting_confirmation{};
};

// Single owner. Provision off the worker stack. A decoded event borrows the input
// and this codec until the next codec call. A failed decode clears the event.
// Encode into disjoint caller storage. Only success publishes a nonzero length.
class Codec {
  public:
    Status decode(Sender from, const Context &context, Text input, Event &out) noexcept;
    Status encode(Sender from, const Context &context, const Event &event, char *out,
                  std::size_t capacity, std::size_t &written) noexcept;

  private:
    std::array<char, text_limit> strings_{};
    std::array<std::uint16_t, text_limit / 5> keys_{};
};

struct Support {
    Count minor{}, max_payload{512};
    Durations durations;
    Names caps;
};
// Validated offer and authorized server policy in, ordered intersection out.
// The server supplies the resume verdict after scope and expiry checks.
// Set utc_ms separately. On success caps borrow the offer. Confirm the decoded
// acknowledgement against that offer before installing a new Context.
Status select(const Hello &offer, const Support &policy, bool restored, Ack &out) noexcept;
Status confirm(const Hello &offer, Text new_sid, const Ack &ack) noexcept;
bool terminal(const Event &event) noexcept;
} // namespace mikrobi::wire
