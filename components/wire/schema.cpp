#include "bindings.hpp"
#include "json.hpp"
#include "mikrobi/wire/streams.hpp"
#include <algorithm>

namespace mikrobi::wire {
namespace {
constexpr Status ok = Status::accept, bad = Status::invalid_control,
                 unsupported = Status::unsupported_profile;
bool listed(Text item, Text words) {
    if (item.empty() || item.find(' ') != Text::npos) {
        return false;
    }
    while (true) {
        const auto n = words.find(' ');
        if (item == words.substr(0, n)) {
            return true;
        }
        if (n == Text::npos) {
            return false;
        }
        words.remove_prefix(n + 1);
    }
}
bool identifier(Text item) {
    return !item.empty() && item.size() <= 64 &&
           item.find_first_not_of(
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == Text::npos;
}
bool tool(Text name) {
    return listed(name, "status volume audio.get audio.set camera.capture wifi.setup schedule.list "
                        "schedule.set schedule.clear bag.scan bag.select bag.rename bag.contents "
                        "bag.play bag.light "
                        "bag.upload bag.remove job.status job.cancel");
}
bool known(Text name) {
    return listed(name, "half_duplex cancel playout silence tools vision bag schedule tuning "
                        "expressions jobs resume");
}
bool mandatory(const Names &names) {
    return names.contains("half_duplex") && names.contains("cancel") && names.contains("playout");
}
bool duration(Count ms) { return ms == 20 || ms == 40 || ms == 60; }
template <class T, std::size_t N, class Check> bool distinct(const List<T, N> &list, Check valid) {
    if (list.size > N) {
        return false;
    }
    for (std::size_t i = 0; i < list.size; ++i) {
        if (!valid(list.items[i])) {
            return false;
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (list.items[j] == list.items[i]) {
                return false;
            }
        }
    }
    return true;
}
bool cap(Count n) { return n >= cap_min && n <= cap_max; }
bool resume_valid(const Resume &r) {
    if (!identifier(r.sid) || r.jobs.size > r.jobs.items.size()) {
        return false;
    }
    for (std::size_t i = 0; i < r.jobs.size; ++i) {
        if (!identifier(r.jobs.items[i].id)) {
            return false;
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (r.jobs.items[i].id == r.jobs.items[j].id) {
                return false;
            }
        }
    }
    return true;
}
Status offer_valid(const Hello &h) {
    if (!identifier(h.board) || !identifier(h.build) || !h.up.size || !h.down.size ||
        !distinct(h.up, duration) || !distinct(h.down, duration) || !distinct(h.caps, identifier) ||
        (h.resume && !resume_valid(*h.resume))) {
        return bad;
    }
    return mandatory(h.caps) && cap(h.max_payload) ? ok : unsupported;
}
Status ack_valid(const Ack &a) {
    if (!distinct(a.caps, identifier) || !listed(a.resume_state, "fresh context expired") ||
        a.utc_ms > 9007199254740991ULL) {
        return bad;
    }
    if (!cap(a.max_payload) || !duration(a.up) || !duration(a.down) || !distinct(a.caps, known) ||
        !mandatory(a.caps) || (a.resume_state != "fresh" && !a.caps.contains("resume"))) {
        return unsupported;
    }
    return ok;
}
Count first(const Durations &offered, const Durations &supported) {
    for (std::size_t i = 0; i < offered.size; ++i) {
        if (supported.contains(offered.items[i])) {
            return offered.items[i];
        }
    }
    return 0;
}
} // namespace

Status select(const Hello &h, const Support &policy, bool restored, Ack &a) noexcept {
    const auto status = offer_valid(h);
    if (status != ok) {
        return status;
    }
    a.minor = std::min(policy.minor, h.minor);
    a.max_payload = std::min(policy.max_payload, h.max_payload);
    a.up = first(h.up, policy.durations);
    a.down = first(h.down, policy.durations);
    a.caps.size = 0;
    for (std::size_t i = 0; i < h.caps.size; ++i) {
        const auto name = h.caps.items[i];
        if (known(name) && policy.caps.contains(name)) {
            a.caps.items[a.caps.size++] = name;
        }
    }
    a.resume_state =
        h.resume && a.caps.contains("resume") ? (restored ? "context" : "expired") : "fresh";
    return ack_valid(a);
}

Status confirm(const Hello &h, Text sid, const Ack &a) noexcept {
    if (offer_valid(h) != ok || ack_valid(a) != ok || !identifier(sid) || a.minor > h.minor ||
        a.max_payload > h.max_payload || !h.up.contains(a.up) || !h.down.contains(a.down) ||
        (h.resume && h.resume->sid == sid)) {
        return unsupported;
    }
    std::size_t next = 0;
    for (std::size_t i = 0; i < h.caps.size && next < a.caps.size; ++i) {
        if (h.caps.items[i] == a.caps.items[next]) {
            ++next;
        }
    }
    const bool continuation = h.resume && a.caps.contains("resume");
    return next == a.caps.size && continuation == (a.resume_state != "fresh") ? ok : unsupported;
}

bool terminal(const Event &e) noexcept {
    auto *err = std::get_if<Error>(&e.body);
    return std::holds_alternative<Goodbye>(e.body) || (err && err->fatal);
}
int close_code(Status status) noexcept {
    switch (status) {
    case Status::invalid_utf8:
        return 1007;
    case Status::policy:
        return 1008;
    case Status::too_large:
        return 1009;
    case Status::invalid_control:
    case Status::invalid_media:
    case Status::unsupported_profile:
        return 1002;
    default:
        return 0;
    }
}

namespace binding {
namespace {
bool presence(Presence rule, bool present) {
    return rule == Presence::optional || present == (rule == Presence::required);
}
bool service(const Body &b, const Context &ctx) {
    const auto has = [&](Text name) { return ctx.caps && ctx.caps->contains(name); };
    if (auto *p = std::get_if<Capabilities>(&b)) {
        return has("tools") && distinct(p->tools, tool);
    }
    if (auto *p = std::get_if<Call>(&b)) {
        return has("tools") && identifier(p->id) && tool(p->name) && p->ttl_ms >= 1 &&
               p->ttl_ms <= 30000;
    }
    if (auto *p = std::get_if<Result>(&b)) {
        return has("tools") && identifier(p->id) &&
               listed(p->status, "ok accepted pending busy denied invalid failed unknown");
    }
    if (auto *p = std::get_if<Job>(&b)) {
        return has("jobs") && identifier(p->id) && p->progress <= 100 &&
               listed(p->state, "queued running waiting_idle uploading done failed cancelled");
    }
    if (auto *p = std::get_if<JobAck>(&b)) {
        return has("jobs") && identifier(p->id);
    }
    if (auto *p = std::get_if<Notify>(&b)) {
        return identifier(p->ref) && ((p->kind == "job_done" && has("jobs")) ||
                                      (p->kind == "departure" && has("schedule")));
    }
    if (auto *p = std::get_if<Health>(&b)) {
        return p->uptime_ms <= 9007199254740991ULL;
    }
    return std::holds_alternative<Timing>(b);
}
bool controls(const Body &b, Sender from, const Context &ctx) {
    const bool device = from == Sender::device;
    if (auto *p = std::get_if<Goodbye>(&b)) {
        return listed(p->reason, "idle sleep shutdown update reconnect");
    }
    if (auto *p = std::get_if<WakeEvent>(&b)) {
        return listed(p->source, "model_a model_b button");
    }
    if (auto *p = std::get_if<ListenOpen>(&b)) {
        return listed(p->origin, "wake button resume") && listed(p->mode, "auto manual") &&
               p->pre_samples <= 8000;
    }
    if (auto *p = std::get_if<ListenClose>(&b)) {
        return (!p->packets || p->samples) &&
               (device ? listed(p->reason, "stop limit")
                       : listed(p->reason, "timeout endpoint") && p->samples % 320 == 0);
    }
    if (auto *p = std::get_if<Silence>(&b)) {
        return ctx.caps && ctx.caps->contains("silence") && p->samples && p->samples <= 4800 &&
               p->samples % 320 == 0;
    }
    if (auto *p = std::get_if<Transcript>(&b)) {
        return !p->final || !p->text.empty();
    }
    if (auto *p = std::get_if<ReplyBegin>(&b)) {
        return listed(p->kind, "answer greeting notice story");
    }
    if (auto *p = std::get_if<MediaBegin>(&b)) {
        return listed(p->role, "answer filler greeting notice story");
    }
    if (auto *p = std::get_if<MediaEnd>(&b)) {
        return (p->packets == 0) == (p->samples == 0);
    }
    if (auto *p = std::get_if<Cue>(&b)) {
        return ctx.caps && ctx.caps->contains("expressions") && identifier(p->emotion);
    }
    if (auto *p = std::get_if<Playout>(&b)) {
        return (p->accepted || (!p->played && !p->queued_ms)) && (!p->drained || !p->queued_ms);
    }
    if (auto *p = std::get_if<TurnEnd>(&b)) {
        return listed(p->outcome, "ok empty failed busy expired") &&
               listed(p->next, "listen idle sleep") &&
               !(p->outcome == "empty" && p->next == "sleep");
    }
    if (auto *p = std::get_if<Cancel>(&b)) {
        return listed(p->reason, "button superseded timeout backpressure media_gap shutdown");
    }
    if (auto *p = std::get_if<Cancelled>(&b)) {
        return p->playback_stream ? device && p->playback_stream % 2 == 0 : !p->played;
    }
    return std::holds_alternative<SpeechStart>(b) || std::holds_alternative<SpeechEnd>(b) ||
           std::holds_alternative<SpeechProgress>(b) || service(b, ctx);
}
} // namespace
Status validate(Sender from, const Context &ctx, Scope scope, const Event &e) noexcept {
    if (!presence(sid(scope), !e.sid.empty()) || !presence(turn(scope), e.turn != 0) ||
        !presence(stream(scope), e.stream != 0) || (!e.sid.empty() && !identifier(e.sid)) ||
        (scope == Scope::upload && e.stream % 2 != 1) ||
        (scope == Scope::playback && e.stream % 2 != 0)) {
        return bad;
    }
    if (auto *h = std::get_if<Hello>(&e.body)) {
        if (!ctx.sid.empty()) {
            return bad;
        }
        if (ctx.board.empty() || h->board != ctx.board) {
            return Status::policy;
        }
        return offer_valid(*h);
    }
    if (auto *a = std::get_if<Ack>(&e.body)) {
        return ctx.sid.empty() ? ack_valid(*a) : bad;
    }
    if (auto *p = std::get_if<Error>(&e.body)) {
        if (e.stream && !e.turn) {
            return bad;
        }
        if (e.sid.empty()) {
            if (!p->fatal || e.turn ||
                (from == Sender::device ? !ctx.awaiting_confirmation : !ctx.sid.empty())) {
                return bad;
            }
        } else if (e.sid != ctx.sid) {
            return bad;
        }
        const Text codes =
            p->fatal ? "unsupported_profile invalid_control invalid_media policy too_large overload"
                     : "busy expired device_offline unsupported_tool invalid_argument media_gap "
                       "provider_timeout retry_capture";
        return listed(p->code, codes) ? ok : bad;
    }
    return !ctx.sid.empty() && ctx.sid == e.sid && controls(e.body, from, ctx) ? ok : bad;
}
} // namespace binding

bool json::telemetry(const Value &map, bool marks) {
    auto rest = map.children();
    while (!rest.raw.empty()) {
        const Text key = rest.take().string();
        Clock n{};
        if (!rest.take().integer(n)) {
            return false;
        }
        if (marks) {
            if (!listed(key, "device_wake_detected device_button_received "
                             "device_feedback_requested device_cue_submitted "
                             "device_resume_requested device_listen_started "
                             "device_playback_drained device_capture_eligible "
                             "device_vad_started device_vad_ended device_preroll_start "
                             "device_first_encode_ready "
                             "device_first_uplink_write device_first_downlink_accepted "
                             "device_first_downlink_decoded "
                             "device_first_pcm_submitted device_tx_progress device_abort_received "
                             "device_abort_last_old_pcm "
                             "device_abort_output_dropped device_abort_turn_fenced "
                             "device_abort_local_work_stopped") ||
                n == 0 || n > 604800000001ULL) {
                return false;
            }
        } else if (listed(key, "device_reset device_app_entry device_first_visible_flush "
                               "device_codec_ready "
                               "device_first_clean_pcm device_wake_ready "
                               "device_association_complete device_hello_complete")) {
            if (!n || n > 604800000001ULL) {
                return false;
            }
        } else if (listed(key, "device_queue_age_us cpu_wall_delta_us cpu_task_delta_us "
                               "cpu_core0_idle_delta_us cpu_core1_idle_delta_us")) {
            if (n > 604800000000ULL) {
                return false;
            }
        } else if (listed(key, "stack_minimum_headroom_bytes internal_free_bytes "
                               "internal_minimum_bytes internal_largest_bytes "
                               "internal_dma_free_bytes internal_dma_minimum_bytes "
                               "internal_dma_largest_bytes psram_free_bytes psram_minimum_bytes "
                               "psram_largest_bytes")) {
            if (n > 1099511627776ULL) {
                return false;
            }
        } else if (listed(key, "queue_high_water lost_capture_blocks sample_gaps drops underruns "
                               "stale_outputs stale_effects timeouts")) {
            if (n > UINT32_MAX) {
                return false;
            }
        } else if (key == "fault_phase" || key == "reconnect_cause") {
            if (!n || n > (key == "fault_phase" ? 13U : 11U)) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}
} // namespace mikrobi::wire
