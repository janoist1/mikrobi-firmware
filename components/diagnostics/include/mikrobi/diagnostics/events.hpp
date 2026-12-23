#ifndef MIKROBI_DIAGNOSTICS_EVENTS_HPP
#define MIKROBI_DIAGNOSTICS_EVENTS_HPP

#include <cstddef>
#include <cstdint>

namespace mikrobi::diag {

// The device events of metrics-v1.0, in the order of the registry, which defines each boundary.
enum class Event : std::uint8_t {
    reset,
    app_entry,
    first_visible_flush,
    codec_ready,
    first_clean_pcm,
    wake_ready,
    association_complete,
    hello_complete,
    wake_detected,
    button_received,
    feedback_requested,
    cue_submitted,
    resume_requested,
    listen_started,
    playback_drained,
    capture_eligible,
    vad_started,
    vad_ended,
    preroll_start,
    first_encode_ready,
    first_uplink_write,
    first_downlink_accepted,
    first_downlink_decoded,
    first_pcm_submitted,
    tx_progress,
    abort_received,
    abort_last_old_pcm,
    abort_output_dropped,
    abort_turn_fenced,
    abort_local_work_stopped,
    queue_sampled,
};
inline constexpr std::size_t event_count = 31;

enum class Origin : std::uint8_t { boot, wake, button, resume };
enum class Outcome : std::uint8_t { ok, empty, failed, busy, expired, cancelled };

// Counters of metrics-v1.0 that the device can observe.
enum class Count : std::uint8_t {
    lost_capture_blocks,
    sample_gaps,
    drops,
    underruns,
    stale_outputs,
    stale_effects,
    timeouts,
    clipped_prefixes,
};
inline constexpr std::size_t count_count = 8;

} // namespace mikrobi::diag

#endif
