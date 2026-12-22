#pragma once
#include "mikrobi/wire/event.hpp"

namespace mikrobi::wire::binding {
enum class Side { device, server, either };
enum class Scope { offer, ack, error, session, correlation, turn, upload, playback, cancel };
constexpr bool permits(Side side, Sender from) {
    return side == Side::either || (side == Side::device) == (from == Sender::device);
}

// PR-028. The same declarations drive decoding, encoding and host export.
template <class IO> void fields(IO &io, Sender from) {
    constexpr Side d = Side::device, s = Side::server, b = Side::either;
    if (auto *p = io.template message<Hello>("hello", d, Scope::offer)) {
        io("minor", p->minor);
        io("board", p->board);
        io("build", p->build);
        io("up", p->up);
        io("down", p->down);
        io("max_payload", p->max_payload);
        io("caps", p->caps);
        io.optional("resume", p->resume);
    }
    if (auto *p = io.template message<Ack>("hello_ack", s, Scope::ack)) {
        io("minor", p->minor);
        io("up", p->up);
        io("down", p->down);
        io("max_payload", p->max_payload);
        io("caps", p->caps);
        io("resume_state", p->resume_state);
        io("utc_ms", p->utc_ms);
    }
    if (auto *p = io.template message<Error>("error", b, Scope::error)) {
        io("code", p->code);
        io("fatal", p->fatal);
        io.optional("retry_ms", p->retry_ms);
    }
    if (auto *p = io.template message<Goodbye>("goodbye", b, Scope::session)) {
        io("reason", p->reason);
    }
    if (auto *p = io.template message<WakeEvent>("wake_event", d, Scope::turn)) {
        io("source", p->source);
        io("greeting", p->greeting);
    }
    if (auto *p = io.template message<ListenOpen>("listen_open", d, Scope::upload)) {
        io("origin", p->origin);
        io("mode", p->mode);
        io("pre_samples", p->pre_samples);
    }
    if (auto *p = io.template message<SpeechStart>("speech_start", d, Scope::upload)) {
        io("sample", p->sample);
    }
    if (auto *p = io.template message<SpeechProgress>("speech_progress", d, Scope::upload)) {
        io("sample", p->sample);
        io("voiced", p->voiced);
    }
    if (auto *p = io.template message<SpeechEnd>("speech_end", d, Scope::upload)) {
        io("sample", p->sample);
    }
    if (auto *p = io.template message<Silence>("silence", d, Scope::upload)) {
        io("sample", p->sample);
        io("samples", p->samples);
    }
    if (auto *p = io.template message<ListenClose>("listen_close", b, Scope::upload)) {
        io("reason", p->reason);
        io("packets", p->packets);
        io("samples", p->samples);
    }
    if (auto *p = io.template message<Transcript>("transcript", s, Scope::turn)) {
        io("text", p->text);
        io("final", p->final);
    }
    if (auto *p = io.template message<ReplyBegin>("reply_begin", s, Scope::turn)) {
        io("kind", p->kind);
    }
    if (auto *p = io.template message<MediaBegin>("media_begin", s, Scope::playback)) {
        io("role", p->role);
    }
    if (auto *p = io.template message<Cue>("cue", s, Scope::playback)) {
        io("sample", p->sample);
        io("emotion", p->emotion);
        io.optional("caption", p->caption);
    }
    if (auto *p = io.template message<MediaEnd>("media_end", s, Scope::playback)) {
        io("packets", p->packets);
        io("samples", p->samples);
    }
    if (auto *p = io.template message<Playout>("playout", d, Scope::playback)) {
        io("accepted", p->accepted);
        io("played", p->played);
        io("queued_ms", p->queued_ms);
        io("underruns", p->underruns);
        io("drained", p->drained);
    }
    if (auto *p = io.template message<TurnEnd>("turn_end", s, Scope::turn)) {
        io("outcome", p->outcome);
        io("next", p->next);
    }
    if (auto *p = io.template message<Cancel>("cancel", b, Scope::cancel)) {
        io("reason", p->reason);
    }
    if (auto *p = io.template message<Cancelled>("cancelled", b, Scope::turn)) {
        if (from == Sender::device) {
            io.report(*p);
        }
    }
    if (auto *p = io.template message<Capabilities>("capabilities", d, Scope::correlation)) {
        io("revision", p->revision);
        io("tools", p->tools);
    }
    if (auto *p = io.template message<Call>("call", s, Scope::correlation)) {
        io("id", p->id);
        io("name", p->name);
        io("args", p->args);
        io("ttl_ms", p->ttl_ms);
    }
    if (auto *p = io.template message<Result>("result", d, Scope::correlation)) {
        io("id", p->id);
        io("status", p->status);
        io.optional("data", p->data);
    }
    if (auto *p = io.template message<Job>("job", b, Scope::correlation)) {
        io("id", p->id);
        io("revision", p->revision);
        io("state", p->state);
        io("progress", p->progress);
        io.optional("reason", p->reason);
    }
    if (auto *p = io.template message<JobAck>("job_ack", b, Scope::correlation)) {
        io("id", p->id);
        io("revision", p->revision);
    }
    if (auto *p = io.template message<Notify>("notify", d, Scope::turn)) {
        io("kind", p->kind);
        io("ref", p->ref);
        io("args", p->args);
    }
    if (auto *p = io.template message<Health>("health", d, Scope::session)) {
        io("uptime_ms", p->uptime_ms);
        io("counters", p->counters);
    }
    if (auto *p = io.template message<Timing>("timing", d, Scope::turn)) {
        io("marks", p->marks);
    }
}
enum class Presence { absent, optional, required };
constexpr Presence sid(Scope scope) {
    return scope == Scope::offer   ? Presence::absent
           : scope == Scope::error ? Presence::optional
                                   : Presence::required;
}
constexpr Presence turn(Scope scope) {
    if (scope == Scope::error || scope == Scope::correlation) {
        return Presence::optional;
    }
    if (scope == Scope::turn || scope == Scope::upload || scope == Scope::playback ||
        scope == Scope::cancel) {
        return Presence::required;
    }
    return Presence::absent;
}
constexpr Presence stream(Scope scope) {
    if (scope == Scope::error || scope == Scope::cancel) {
        return Presence::optional;
    }
    return scope == Scope::upload || scope == Scope::playback ? Presence::required
                                                              : Presence::absent;
}
Status validate(Sender from, const Context &context, Scope scope, const Event &e) noexcept;
} // namespace mikrobi::wire::binding
