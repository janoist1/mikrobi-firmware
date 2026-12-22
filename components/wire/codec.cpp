#include "bindings.hpp"
#include "json.hpp"
#include "mikrobi/contract/contract.hpp"

#include <cstring>
#include <type_traits>

namespace mikrobi::wire {
namespace {
using binding::Presence;
using binding::Scope;
using binding::Side;
using json::Value;
constexpr Status ok = Status::accept, bad = Status::invalid_control;
bool read(const Value &v, Text &out) {
    out = v.string();
    return v.is('"');
}
bool read(const Value &v, Count &out) {
    Clock n{};
    if (!v.integer(n) || n > UINT32_MAX) {
        return false;
    }
    out = static_cast<Count>(n);
    return true;
}
bool read(const Value &v, Clock &out) { return v.integer(out); }
bool read(const Value &v, bool &out) {
    out = v.raw == "true";
    return out || v.raw == "false";
}
bool read(const Value &v, Object &out) {
    out.json = v.raw;
    return v.is('{');
}
bool read(const Value &v, JobRef &job) {
    return read(v.member("id"), job.id) && read(v.member("revision"), job.revision);
}
template <class T, std::size_t N> bool read(const Value &v, List<T, N> &list) {
    if (!v.is('[')) {
        return false;
    }
    list.size = 0;
    auto rest = v.children();
    while (!rest.raw.empty()) {
        if (list.size == N || !read(rest.take(), list.items[list.size])) {
            return false;
        }
        ++list.size;
    }
    return true;
}
bool read(const Value &v, Resume &r) {
    return read(v.member("sid"), r.sid) && read(v.member("turn"), r.turn) &&
           read(v.member("jobs"), r.jobs);
}
bool valid_map(Text key, const Value &v) {
    if (key == "counters" || key == "marks") {
        return json::telemetry(v, key == "marks");
    }
    return true;
}

struct Reader {
    Event &e;
    Sender from;
    Value root;
    Text type;
    Scope scope{};
    bool good = true;

    template <class T> void operator()(Text name, T &out) {
        const auto v = root.member(name);
        good = good && read(v, out) && valid_map(name, v);
    }
    template <class T> void optional(Text name, std::optional<T> &out) {
        const auto v = root.member(name);
        if (!v.raw.empty()) {
            good = good && read(v, out.emplace());
        }
    }
    void report(Cancelled &p) {
        if (!root.member("playback_stream").raw.empty() || !root.member("played").raw.empty()) {
            (*this)("playback_stream", p.playback_stream);
            (*this)("played", p.played);
            good = good && p.playback_stream != 0;
        }
    }
    void id(Text key, Presence rule, Count &out) {
        if (rule != Presence::absent) {
            const auto v = root.member(key);
            if (!v.raw.empty()) {
                good = good && read(v, out) && out != 0;
            }
        }
    }
    template <class T> T *message(Text name, Side side, Scope level) {
        if (name != type || !binding::permits(side, from)) {
            return nullptr;
        }
        scope = level;
        const auto sid = root.member("sid");
        if (binding::sid(level) != Presence::absent && !sid.raw.empty()) {
            good = read(sid, e.sid) && !e.sid.empty();
        }
        id("turn", binding::turn(level), e.turn);
        id("stream", binding::stream(level), e.stream);
        if (type == "cancelled" && from == Sender::server &&
            (!root.member("playback_stream").raw.empty() || !root.member("played").raw.empty())) {
            good = false;
        }
        return &e.body.emplace<T>();
    }
};

struct Writer {
    const Event &e;
    Sender from;
    char *out;
    std::size_t capacity;
    std::size_t size{};
    Status status = bad;
    Scope scope{};
    Text object{}, object_name{};

    void append(Text text) {
        if (status != ok || text.empty()) {
            return;
        }
        if (text.size() > text_limit - size) {
            status = Status::too_large;
            return;
        }
        if (text.size() > capacity - size) {
            status = Status::capacity;
            return;
        }
        std::memcpy(out + size, text.data(), text.size());
        size += text.size();
    }
    void string(Text text) {
        if (text.size() > 2048) {
            status = Status::too_large;
            return;
        }
        if (!json::valid_utf8(text)) {
            status = Status::invalid_utf8;
            return;
        }
        append("\"");
        constexpr Text digits = "0123456789abcdef";
        constexpr Text controls = "\b\f\n\r\t";
        for (char c : text) {
            auto n = static_cast<unsigned char>(c);
            const auto code = controls.find(c);
            if (code != Text::npos) {
                const char escape[] = {'\\', "bfnrt"[code]};
                append({escape, 2});
            } else if (n < 32) {
                const char escape[] = {'\\', 'u', '0', '0', digits[n / 16], digits[n % 16]};
                append({escape, 6});
            } else {
                if (c == '\\' || c == '"') {
                    append("\\");
                }
                append({&c, 1});
            }
        }
        append("\"");
    }
    void number(Clock n) {
        char digits[20];
        auto pos = sizeof(digits);
        do {
            digits[--pos] = static_cast<char>('0' + n % 10);
            n /= 10;
        } while (n);
        append({digits + pos, sizeof(digits) - pos});
    }
    void value(Text v) { string(v); }
    void value(bool v) { append(v ? "true" : "false"); }
    void value(Count v) { number(v); }
    void value(Clock v) { number(v); }
    void value(const Object &v) {
        object = v.json;
        append(object);
    }
    void value(const JobRef &v) {
        append("{\"id\":");
        string(v.id);
        (*this)("revision", v.revision);
        append("}");
    }
    template <class T, std::size_t N> void value(const List<T, N> &list) {
        if (list.size > N) {
            status = bad;
            return;
        }
        append("[");
        for (std::size_t i = 0; i < list.size; ++i) {
            if (i) {
                append(",");
            }
            value(list.items[i]);
        }
        append("]");
    }
    void value(const Resume &r) {
        append("{\"sid\":");
        string(r.sid);
        (*this)("turn", r.turn);
        (*this)("jobs", r.jobs);
        append("}");
    }
    template <class T> void operator()(Text name, const T &v) {
        append(",\"");
        append(name);
        append("\":");
        if constexpr (std::is_same_v<T, Object>) {
            object_name = name;
        }
        value(v);
    }
    template <class T> void optional(Text name, const std::optional<T> &v) {
        if (v) {
            (*this)(name, *v);
        }
    }
    void report(Cancelled p) {
        if (p.playback_stream) {
            (*this)("playback_stream", p.playback_stream);
            (*this)("played", p.played);
        }
    }
    template <class T> const T *message(Text name, Side side, Scope level) {
        const auto *p = std::get_if<T>(&e.body);
        if (!p || !binding::permits(side, from)) {
            return nullptr;
        }
        status = ok;
        scope = level;
        append("{\"type\":");
        string(name);
        append(",\"v\":1");
        if (!e.sid.empty()) {
            (*this)("sid", e.sid);
        }
        if (e.turn) {
            (*this)("turn", e.turn);
        }
        if (e.stream) {
            (*this)("stream", e.stream);
        }
        return p;
    }
};
} // namespace

Status Codec::decode(Sender from, const Context &context, Text input, Event &out) noexcept {
    out = {};
    Value root;
    auto status = json::parse(input, strings_.data(), keys_.data(), root);
    if (status != ok) {
        return status;
    }
    Count version{};
    if (!read(root.member("v"), version)) {
        return bad;
    }
    if (version != 1) {
        return Status::unsupported_profile;
    }
    Reader reader{out, from, root, root.member("type").string()};
    binding::fields(reader, from);
    status = reader.good ? binding::validate(from, context, reader.scope, out) : bad;
    if (status != ok) {
        out = {};
    }
    MIKROBI_ENSURE((status == ok) != std::holds_alternative<std::monostate>(out.body));
    return status;
}
Status Codec::encode(Sender from, const Context &context, const Event &event, char *out,
                     std::size_t capacity, std::size_t &written) noexcept {
    written = 0;
    if (!out) {
        return Status::capacity;
    }
    Writer writer{event, from, out, capacity};
    binding::fields(writer, from);
    writer.append("}");
    if (writer.status != ok) {
        return writer.status;
    }
    const auto status = binding::validate(from, context, writer.scope, event);
    if (status != ok) {
        return status;
    }
    // Validate the one opaque field in isolation so it cannot inject siblings.
    if (!writer.object_name.empty()) {
        Value map;
        auto check = json::parse(writer.object, strings_.data(), keys_.data(), map, 1);
        if (check != ok) {
            return check;
        }
        if (!valid_map(writer.object_name, map)) {
            return bad;
        }
    }
    written = writer.size;
    MIKROBI_ENSURE(written && written <= capacity && written <= text_limit);
    return ok;
}
} // namespace mikrobi::wire
