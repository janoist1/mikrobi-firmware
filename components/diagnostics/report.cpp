#include "mikrobi/diagnostics/report.hpp"

#include <algorithm>
#include <cstring>

namespace mikrobi::diag {

namespace {

// The names of the registry, without the prefix "device_". A test compares them with it.
constexpr std::array<std::string_view, event_count> event_names{
    "reset",
    "app_entry",
    "first_visible_flush",
    "codec_ready",
    "first_clean_pcm",
    "wake_ready",
    "association_complete",
    "hello_complete",
    "wake_detected",
    "button_received",
    "feedback_requested",
    "cue_submitted",
    "resume_requested",
    "listen_started",
    "playback_drained",
    "capture_eligible",
    "vad_started",
    "vad_ended",
    "preroll_start",
    "first_encode_ready",
    "first_uplink_write",
    "first_downlink_accepted",
    "first_downlink_decoded",
    "first_pcm_submitted",
    "tx_progress",
    "abort_received",
    "abort_last_old_pcm",
    "abort_output_dropped",
    "abort_turn_fenced",
    "abort_local_work_stopped",
    "queue_sampled",
};
constexpr std::array<std::string_view, count_count> count_names{
    "lost_capture_blocks", "sample_gaps",   "drops",    "underruns",
    "stale_outputs",       "stale_effects", "timeouts", "clipped_prefixes",
};
constexpr std::array<std::string_view, 4> origin_names{"boot", "wake", "button", "resume"};
constexpr std::array<std::string_view, 6> outcome_names{"ok",   "empty",   "failed",
                                                        "busy", "expired", "cancelled"};
constexpr std::uint64_t longest_us = 604'800'000'000; // Seven days, the limit of the registry.

// Text in a small buffer, because the caller may have a small stack.
class Text {
  public:
    explicit Text(const Output &output) noexcept : output_(output) {}
    Text(const Text &) = delete;
    Text &operator=(const Text &) = delete;
    ~Text() { flush(); }

    Text &operator<<(std::string_view text) noexcept {
        while (!text.empty()) {
            const auto size = std::min(text.size(), buffer_.size() - used_);
            std::memcpy(buffer_.data() + used_, text.data(), size);
            used_ += size;
            text.remove_prefix(size);
            if (used_ == buffer_.size()) {
                flush();
            }
        }
        return *this;
    }
    Text &operator<<(std::uint64_t number) noexcept {
        std::array<char, 20> digits;
        auto first = digits.size();
        do {
            digits[--first] = static_cast<char>('0' + number % 10);
            number /= 10;
        } while (number != 0);
        return *this << std::string_view{digits.data() + first, digits.size() - first};
    }
    Text &operator<<(std::optional<std::uint32_t> number) noexcept {
        return number ? *this << std::uint64_t{*number} : *this << "null";
    }

  private:
    void flush() noexcept {
        if (used_ > 0) {
            output_.write(output_.context, {buffer_.data(), used_});
            used_ = 0;
        }
    }

    const Output &output_;
    std::size_t used_{};
    std::array<char, 128> buffer_{};
};

// The members of one JSON object.
class Members {
  public:
    explicit Members(Text &text) noexcept : text_(text) { text_ << "{"; }
    Text &key(std::string_view prefix, std::string_view name) noexcept {
        text_ << (first_ ? "\"" : ",\"") << prefix << name << "\":";
        first_ = false;
        return text_;
    }
    void end() noexcept { text_ << "}"; }

  private:
    Text &text_;
    bool first_ = true;
};

constexpr bool between(Event event, Event first, Event last) noexcept {
    return event >= first && event <= last;
}

// An event that cannot happen in this turn is left out. One that did not happen is null.
bool applies(const Turn &turn, Event event) noexcept {
    if (turn.at_us(event)) {
        return true;
    }
    if (between(event, Event::reset, Event::hello_complete)) {
        return turn.origin == Origin::boot;
    }
    if (between(event, Event::abort_received, Event::abort_local_work_stopped)) {
        return turn.outcome == Outcome::cancelled;
    }
    switch (event) {
    case Event::wake_detected:
        return turn.origin == Origin::wake;
    case Event::button_received:
        return turn.origin == Origin::button;
    case Event::resume_requested:
        return turn.origin == Origin::resume;
    case Event::queue_sampled:
        return false;
    default:
        return turn.origin != Origin::boot;
    }
}

void latency(Text &text, const Turn &turn) noexcept {
    constexpr std::array origins{Event::wake_detected, Event::button_received,
                                 Event::resume_requested};
    const auto origin = turn.at_us(origins[static_cast<std::size_t>(turn.origin) - 1]);
    const auto stamp = [&](std::string_view name, Event event) {
        const auto at = turn.at_us(event);
        text << " " << name << "=";
        if (at && origin && *at >= *origin && *at - *origin <= longest_us) {
            text << (*at - *origin) / 1000;
        } else {
            text << "-";
        }
    };
    text << "LATENCY reason=" << (turn.outcome == Outcome::cancelled ? "abort" : "turn");
    stamp("wake", Event::wake_detected);
    stamp("button", Event::button_received);
    stamp("resume", Event::resume_requested);
    text << " open=- opened=-";
    stamp("listen", Event::listen_started);
    stamp("up1", Event::first_uplink_write);
    text << " tts_start=-";
    stamp("down1", Event::first_downlink_accepted);
    stamp("pcm1", Event::first_pcm_submitted);
    text << " tts_stop=-\n";
}

void markers(Text &text, const Turn &turn) noexcept {
    // The registry counts from one at the first observed instant.
    auto start = UINT64_MAX;
    for (std::size_t i = 0; i < event_count; ++i) {
        start = std::min(start, turn.at_us(static_cast<Event>(i)).value_or(UINT64_MAX));
    }
    Members marks{text};
    for (std::size_t i = 0; i < event_count; ++i) {
        const auto event = static_cast<Event>(i);
        if (!applies(turn, event)) {
            continue;
        }
        marks.key("device_", event_names[i]);
        const auto at = turn.at_us(event);
        if (at && *at - start <= longest_us) {
            text << *at - start + 1;
        } else {
            text << "null";
        }
    }
    marks.end();
}

void json(Text &text, const Turn &turn) noexcept {
    text << "{\"attempt\":" << turn.attempt << ",\"origin\":\""
         << origin_names[static_cast<std::size_t>(turn.origin)] << "\"";
    if (turn.outcome) {
        text << ",\"outcome\":\"" << outcome_names[static_cast<std::size_t>(*turn.outcome)] << "\"";
    }
    text << ",\"incomplete\":" << (turn.incomplete ? "true" : "false")
         << ",\"markers\":{\"device\":";
    markers(text, turn);
    text << "},\"counters\":";
    Members counters{text};
    for (std::size_t i = 0; i < count_count; ++i) {
        counters.key("", count_names[i]);
        text << (turn.incomplete ? std::nullopt : turn.counts[i]);
    }
    if (turn.at_us(Event::queue_sampled)) {
        counters.key("", "device_queue_age_us") << turn.queue_age_us;
    }
    counters.end();
    text << "}\n";
}

} // namespace

void report(const Output &output, const Journal &journal, std::uint32_t events_lost) noexcept {
    Text text{output};
    for (std::size_t i = 0; i < journal.size(); ++i) {
        if (journal[i].origin != Origin::boot && !journal[i].incomplete) {
            latency(text, journal[i]);
        }
        json(text, journal[i]);
    }
    text << "diagnostics: events_lost " << events_lost << " turns_lost " << journal.turns_lost()
         << " unmatched " << journal.unmatched() << "\n";
}

void report(const Output &output, const Heap &heap) noexcept {
    Text{output} << "internal: free " << heap.internal.free << ", min " << heap.internal.minimum
                 << ", largest " << heap.internal.largest << " | dma free " << heap.dma.free
                 << ", largest " << heap.dma.largest << " | psram free " << heap.psram.free
                 << ", largest " << heap.psram.largest << "\n";
}

void report(const Output &output, const Cpu &cpu) noexcept {
    // The parser takes 12 digits, which last eleven days. It refuses a pair across the wrap.
    Text{output} << "cpu: wall_us " << cpu.wall_us % 1'000'000'000'000 << ", idle0_us "
                 << cpu.idle_us[0] << ", idle1_us " << cpu.idle_us[1] << "\n";
}

void report_window(const Output &output, const Heap &heap) noexcept {
    Text text{output};
    text << "{\"counters\":";
    Members counters{text};
    const auto memory = [&counters](std::string_view name, const Memory &value) {
        counters.key(name, "_free_bytes") << value.free;
        counters.key(name, "_minimum_bytes") << value.minimum;
        counters.key(name, "_largest_bytes") << value.largest;
    };
    memory("internal", heap.internal);
    memory("internal_dma", heap.dma);
    memory("psram", heap.psram);
    counters.end();
    text << "}\n";
}

void report(const Output &output, const Task *tasks, std::size_t size) noexcept {
    Text text{output};
    text << "stack:";
    auto smallest = UINT32_MAX;
    for (std::size_t i = 0; i < size; ++i) {
        const auto &task = tasks[i];
        smallest = std::min(smallest, task.stack_headroom_bytes);
        text << (i == 0 ? " task " : " | task ") << task.number << " prio " << task.priority
             << " headroom " << task.stack_headroom_bytes;
    }
    text << "\n{\"counters\":{\"stack_minimum_headroom_bytes\":";
    text << (size > 0 ? std::optional{smallest} : std::nullopt) << "}}\n";
}

void report(const Output &output, const Recorder &recorder) noexcept {
    Text text{output};
    text << "{\"counters\":";
    Members counters{text};
    for (std::size_t i = 0; i < count_count; ++i) {
        const auto count = static_cast<Count>(i);
        counters.key("", count_names[i])
            << (recorder.watched(count) ? std::optional{recorder.total(count)} : std::nullopt);
    }
    counters.end();
    text << "}\n";
}

} // namespace mikrobi::diag
