#include "mikrobi/wire/streams.hpp"
#include <cstring>
#include <deque>
#include <doctest.h>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace mikrobi::wire {
struct StreamFixture {
    // PR-005 arithmetic probes seed independent counters unreachable by wire input.
    static void seed(Streams &s, Text phase, Count turn, Count up, Count down, Count packets,
                     Count samples) {
        s.up_.id = up;
        s.down_.id = down;
        if (phase == "capture" || phase == "playing" || phase == "draining") {
            const auto direction = phase == "capture" ? Sender::device : Sender::server;
            auto &t = direction == Sender::device ? s.up_ : s.down_;
            const auto id = t.id;
            t.id = id > 2 ? id - 2 : 0;
            REQUIRE(s.open(direction, turn, id) == Status::accept);
            t.packets = packets;
            t.samples = samples;
            if (phase == "draining") {
                REQUIRE(s.end(turn, id, {packets, samples}) == Status::accept);
            }
        }
    }
    static void wrap() {
        Streams s(Sender::device);
        REQUIRE(s.reset({0, 512, 20, 20, {}, "fresh", 0}));
        s.up_.id = UINT32_MAX;
        CHECK(s.open(Sender::device, 1, 1) == Status::invalid_control);
        s.down_.id = UINT32_MAX - 1;
        CHECK(s.open(Sender::server, 1, 2) == Status::invalid_control);
        seed(s, "capture", 1, 1, 0, UINT32_MAX, 0);
        HeaderBytes bytes;
        CHECK_FALSE(write_header({1, UINT32_MAX, 0, false}, bytes));
    }
};
namespace {
constexpr Sender D = Sender::device, S = Sender::server;
constexpr Status ok = Status::accept, bad = Status::invalid_control, drop = Status::discard;
std::string bytes(Text hex) {
    std::string result;
    REQUIRE(hex.size() % 2 == 0);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        result += static_cast<char>(std::stoul(std::string(hex.substr(i, 2)), nullptr, 16));
    }
    return result;
}
Text label(Status s) {
    switch (s) {
    case Status::accept:
        return "accept";
    case Status::discard:
        return "discard";
    case Status::media_gap:
        return "media_gap";
    case Status::invalid_media:
        return "invalid_media";
    case Status::unsupported_profile:
        return "unsupported_profile";
    case Status::too_large:
        return "too_large";
    case Status::policy:
        return "policy";
    case Status::invalid_utf8:
    case Status::invalid_control:
        return "invalid_control";
    default:
        return "unexpected";
    }
}
struct Message {
    Codec reader;
    std::string raw;
    Event e;
    Status read(Sender from, const Context &context, Text hex) {
        raw = bytes(hex);
        return reader.decode(from, context, raw, e);
    }
};
struct Record {
    bool matches{};
    Clock age{};
    Count last{};
};

// Host peer only. Model committed traffic, writer withdrawal and turn legality
// independently of the expected column. FW-020 owns the actual turn machine.
struct Replay {
    explicit Replay(Sender local) : me(local), streams(local) {}
    Sender me;
    Streams streams;
    std::deque<Message> received;
    std::map<std::string, Record> records;
    std::string sid, phase;
    Hello policy;
    Ack selected;
    unsigned session{};
    Count turn{}, settled{}, restored{}, playback{}, played{}, upload{};
    Clock uptime{};
    bool blocked{}, ended{}, retired{}, pending{}, peer_cancel{}, acknowledged{}, confirmed{};
    bool final_text{}, answer{}, notice{}, greeting{};
    Text kind;
    Frame frame;
    Boundary end;
    std::vector<std::string> waiting, output;

    Context context() const { return {policy.board, sid, &selected.caps, me == S && !confirmed}; }
    static std::string encode(Sender from, const Event &e, const Context &c) {
        Codec writer;
        std::array<char, text_limit> buffer{};
        std::size_t n{};
        REQUIRE(writer.encode(from, c, e, buffer.data(), buffer.size(), n) == ok);
        return std::string(buffer.data(), n);
    }
    void setup(std::istream &in) {
        std::string board, offer, initial;
        Count up{}, down{}, packets{}, samples{}, count{};
        in >> board >> offer >> initial >> phase >> turn >> up >> down >> packets >> samples >>
            count;
        auto &m = received.emplace_back();
        REQUIRE(m.read(D, {board, {}}, offer) == ok);
        policy = std::get<Hello>(m.e.body);
        if (initial != "-") {
            auto &a = received.emplace_back();
            REQUIRE(a.read(S, {}, initial) == ok);
            sid = "s1";
            session = 1;
            selected = std::get<Ack>(a.e.body);
            REQUIRE(streams.reset(selected));
            StreamFixture::seed(streams, phase, turn, up, down, packets, samples);
            retired = phase == "idle";
            upload = up;
            playback = down;
        }
        for (Count i = 0; i < count; ++i) {
            std::string name;
            Record r;
            in >> name >> r.matches >> r.age >> r.last;
            records.emplace(name, r);
        }
    }

    Status hello(const Hello &offer) {
        bool restore = false;
        if (offer.resume) {
            auto it = records.find(std::string(offer.resume->sid));
            if (it != records.end()) {
                const auto &r = it->second;
                restore = r.matches && r.age <= 60000 && offer.resume->turn <= r.last;
            }
        }
        const Support server{policy.minor, policy.max_payload, policy.up, policy.caps};
        auto status = select(offer, server, restore, selected);
        if (status != ok) {
            return status;
        }
        do {
            sid = "s" + std::to_string(++session);
        } while (offer.resume && sid == offer.resume->sid);
        restored = selected.resume_state == "context" ? offer.resume->turn : 0;
        REQUIRE(confirm(offer, sid, selected) == ok);
        REQUIRE(streams.reset(selected));
        return ok;
    }
    Status reconnect() {
        const auto status = ended ? ok : Status::policy;
        if (!sid.empty()) {
            records[sid] = {true, 0, settled};
        }
        sid.clear();
        phase = "idle";
        waiting.clear();
        turn = settled = restored = 0;
        blocked = ended = pending = confirmed = false;
        uptime = 0;
        return status;
    }
    void fence() {
        retired = true;
        streams.fence();
        waiting.clear();
    }
    Status cancel(Sender from) {
        if (from == me) {
            pending = true;
            fence();
        } else {
            if (peer_cancel) {
                return drop;
            }
            if (acknowledged || (retired && !pending && me == D)) {
                return bad;
            }
            peer_cancel = true;
            if (!retired) {
                fence();
            }
            auto ack = encode(
                me, {sid, turn, 0, me == D ? Cancelled{playback, played} : Cancelled{}}, context());
            (blocked ? waiting : output).push_back("t" + ack);
        }
        if (!blocked) {
            settled = turn;
        }
        return ok;
    }

    Status begin(const Event &e) {
        const auto *open = std::get_if<ListenOpen>(&e.body);
        const auto *wake = std::get_if<WakeEvent>(&e.body);
        const bool reserved = open && phase == "reserved" && e.turn == turn;
        if (!reserved) {
            if (e.turn != turn + 1 || pending || (!retired && turn != 0)) {
                return bad;
            }
            turn = e.turn;
            playback = played = upload = 0;
            greeting = wake && wake->greeting;
            notice = std::holds_alternative<Notify>(e.body);
            peer_cancel = acknowledged = final_text = retired = answer = false;
            phase = greeting || notice ? "thinking" : "reserved";
        } else if (retired && !pending) {
            return bad;
        }
        if (!open) {
            return ok;
        }
        phase = "capture";
        upload = e.stream;
        return streams.open(D, turn, upload, open->pre_samples, open->mode == "manual", retired);
    }
    Status reply(const Event &e) {
        if (auto *r = std::get_if<ReplyBegin>(&e.body)) {
            if (phase != "thinking" || greeting != (r->kind == "greeting") ||
                notice != (r->kind == "notice")) {
                return bad;
            }
            kind = r->kind;
            phase = "reply";
        } else if (auto *m = std::get_if<MediaBegin>(&e.body)) {
            const bool filler = m->role == "filler" && (kind == "answer" || kind == "story");
            if (phase != "reply" || answer || (!filler && m->role != kind) ||
                (retired && !pending)) {
                return bad;
            }
            phase = "playing";
            answer = !filler;
            if (!retired) {
                playback = e.stream;
                played = 0;
            }
            return streams.open(S, turn, e.stream, 0, false, retired);
        } else if (auto *last = std::get_if<TurnEnd>(&e.body)) {
            if (retired && !pending) {
                return bad;
            }
            if (phase != "thinking" && phase != "reply") {
                return bad;
            }
            if ((last->outcome == "ok" && (!answer || !played)) ||
                (last->outcome == "empty" && (phase != "thinking" || !upload || final_text)) ||
                (last->outcome == "busy" && answer) ||
                (answer && !played && last->outcome != "failed") ||
                (notice && last->next == "listen")) {
                return bad;
            }
            phase = "idle";
            settled = turn;
            if (!retired) {
                fence();
                return ok;
            }
        }
        return retired ? drop : ok;
    }
    Status media(Sender from, const Event &e) {
        const auto &body = e.body;
        if (auto *c = std::get_if<ListenClose>(&body)) {
            if (final_text) {
                return bad;
            }
            if (phase == "capture") {
                phase = "thinking";
            }
            if (retired) {
                return drop;
            }
            if (from == S && me == D) {
                waiting.clear();
            }
            auto result = streams.close(from, turn, e.stream, *c);
            end = streams.boundary(D);
            return result;
        }
        if (retired) {
            return drop;
        }
        if (auto *p = std::get_if<Playout>(&body)) {
            auto result = streams.playout(turn, e.stream, *p);
            if (result == ok) {
                played = p->played;
                if (p->drained) {
                    phase = "reply";
                }
            }
            return result;
        }
        if (auto *m = std::get_if<MediaEnd>(&body)) {
            auto result = streams.end(turn, e.stream, *m);
            if (result == ok) {
                phase = "draining";
            }
            end = streams.boundary(S);
            return result;
        }
        if (auto *s = std::get_if<Silence>(&body)) {
            return streams.silence(turn, e.stream, *s);
        }
        if (auto *t = std::get_if<Transcript>(&body)) {
            if (t->final) {
                final_text = true;
            }
        }
        if (std::holds_alternative<Cue>(body)) {
            return phase == "playing" ? streams.lookup(S, e.stream) : bad;
        }
        return ok;
    }
    Status control(Sender from, const Event &e) {
        const auto &body = e.body;
        if (auto *h = std::get_if<Hello>(&body)) {
            return hello(*h);
        }
        if (auto *a = std::get_if<Ack>(&body)) {
            selected = *a;
            return confirm(policy, e.sid, selected);
        }
        if (terminal(e)) {
            ended = true;
            fence();
            return ok;
        }
        if (!confirmed && from == D) {
            if (selected.resume_state == "context") {
                records.clear();
            }
            confirmed = true;
        }
        if (auto *h = std::get_if<Health>(&body)) {
            if (h->uptime_ms < uptime) {
                return bad;
            }
            uptime = h->uptime_ms;
            return ok;
        }
        if (std::holds_alternative<Timing>(body)) {
            return e.turn < turn || (e.turn == turn && retired) ? ok : bad;
        }
        if (std::holds_alternative<WakeEvent>(body) || std::holds_alternative<Notify>(body) ||
            std::holds_alternative<ListenOpen>(body)) {
            return begin(e);
        }
        if (e.turn > turn) {
            return bad;
        }
        if (e.turn < turn) {
            return std::holds_alternative<MediaBegin>(body) ? bad : drop;
        }
        if (std::holds_alternative<Cancel>(body) || std::holds_alternative<Error>(body)) {
            if (e.stream && e.stream != upload && e.stream != playback) {
                return bad;
            }
            if (std::holds_alternative<Cancel>(body)) {
                return cancel(from);
            }
        }
        if (auto *a = std::get_if<Cancelled>(&body)) {
            if (!pending) {
                return retired ? drop : bad;
            }
            if (from == D && !streams.valid_report(turn, *a, peer_cancel)) {
                return bad;
            }
            pending = false;
            acknowledged = true;
            return ok;
        }
        if (std::holds_alternative<ReplyBegin>(body) || std::holds_alternative<MediaBegin>(body) ||
            std::holds_alternative<TurnEnd>(body)) {
            return reply(e);
        }
        return media(from, e);
    }

    Status binary(Sender from, Text raw) {
        if (sid.empty()) {
            return bad;
        }
        if (blocked && from == me) {
            waiting.push_back("b" + std::string(raw));
            return ok;
        }
        const auto status = streams.packet(from, raw, frame);
        if (status == ok) {
            HeaderBytes b;
            REQUIRE(write_header(frame.header, b));
            CHECK(std::memcmp(raw.data(), b.data(), b.size()) == 0);
        }
        return status;
    }
    Status step(Text input) {
        output.clear();
        if (input == "reconnect") {
            return reconnect();
        }
        if (input == "block") {
            blocked = true;
            return ok;
        }
        if (input == "unblock") {
            blocked = false;
            output.swap(waiting);
            for (const auto &item : output) {
                if (item[0] == 'b') {
                    REQUIRE(binary(me, Text(item).substr(1)) == ok);
                } else {
                    auto &m = received.emplace_back();
                    REQUIRE(m.reader.decode(me, context(), Text(item).substr(1), m.e) == ok);
                    if (std::holds_alternative<MediaEnd>(m.e.body) ||
                        std::holds_alternative<TurnEnd>(m.e.body)) {
                        REQUIRE(control(me, m.e) == ok);
                    }
                }
            }
            return ok;
        }
        if (ended) {
            return drop;
        }
        Sender from = input[0] == 'D' ? D : S;
        if (input[1] == 'b') {
            return binary(from, bytes(input.substr(2)));
        }
        auto &m = received.emplace_back();
        auto c = context();
        auto status = m.read(from, c, input.substr(2));
        if (status != ok) {
            ended = true;
            return status;
        }
        auto wire = encode(from, m.e, c);
        Message round;
        REQUIRE(round.reader.decode(from, c, wire, round.e) == ok);
        CHECK(static_cast<bool>(encode(from, round.e, c) == wire));
        if (from == me && blocked) {
            if (std::holds_alternative<Cancel>(m.e.body) ||
                (me == S && std::holds_alternative<ListenClose>(m.e.body))) {
                REQUIRE(control(from, m.e) == ok);
            }
            waiting.push_back("t" + wire);
            return ok;
        }
        return control(from, m.e);
    }

    void check_details(std::istream &in, Text input) {
        std::string detail;
        in >> detail;
        if (detail == "frame") {
            Count id{}, seq{}, sample{}, size{}, ms{}, samples{}, limit{};
            bool final{};
            in >> id >> seq >> sample >> final >> size >> ms >> samples >> limit;
            CHECK(frame.header.stream == id);
            CHECK(frame.header.seq == seq);
            CHECK(frame.header.sample == sample);
            CHECK(frame.header.final == final);
            CHECK((input.size() - 2) / 2 == size + 16);
            CHECK(frame.duration_ms == ms);
            CHECK(frame.samples == samples);
            CHECK(frame.end == limit);
        } else if (detail == "end") {
            Boundary b;
            in >> b.packets >> b.samples >> b.trimmed;
            CHECK(end.packets == b.packets);
            CHECK(end.samples == b.samples);
            CHECK(end.trimmed == b.trimmed);
        } else if (detail == "profile") {
            Message a;
            std::string hex;
            Count count{};
            in >> hex >> count;
            REQUIRE(a.read(S, {}, hex) == ok);
            Ack actual = selected;
            actual.utc_ms = 0;
            CHECK(static_cast<bool>(encode(S, {"s1", 0, 0, actual}, {}) == encode(S, a.e, {})));
            CHECK(restored == count);
        } else {
            REQUIRE(detail == "none");
        }
        std::size_t n{};
        in >> n;
        REQUIRE(output.size() == n);
        for (const auto &item : output) {
            std::string expected;
            in >> expected;
            if (expected[0] == 'b') {
                CHECK(static_cast<bool>(item == "b" + bytes(Text(expected).substr(1))));
            } else {
                Message m;
                REQUIRE(m.read(me, context(), Text(expected).substr(1)) == ok);
                CHECK(static_cast<bool>(item == "t" + encode(me, m.e, context())));
            }
        }
    }
    void run(std::istream &in) {
        setup(in);
        int steps{};
        in >> steps;
        REQUIRE(steps > 0);
        for (int i = 0; i < steps; ++i) {
            CAPTURE(i);
            std::string input, expected;
            int close{};
            in >> input >> expected >> close;
            REQUIRE(in.good());
            auto status = step(input);
            Text actual = label(status);
            if (status == ok && input != "reconnect") {
                if (input == "block" || input == "unblock") {
                    actual = "committed";
                } else if (input[0] == (me == D ? 'D' : 'S')) {
                    actual = blocked ? "queued" : "sent";
                }
            }
            REQUIRE(actual == expected);
            REQUIRE(close_code(status) == close);
            check_details(in, input);
        }
    }
};

} // namespace
} // namespace mikrobi::wire

using namespace mikrobi::wire;
TEST_CASE("all frozen v1 outcomes in both directions") {
    std::ifstream in(WIRE_VECTORS);
    std::string digest;
    in >> digest;
    REQUIRE(digest == schema_digest);
    const std::map<std::string, int> counts{{"admission", 28}, {"crossings", 38},  {"endings", 27},
                                            {"envelope", 48},  {"fencing", 22},    {"hello", 69},
                                            {"lifecycle", 25}, {"media_down", 23}, {"media_up", 48},
                                            {"playback", 27}};
    for (const auto &[name, count] : counts) {
        std::string file;
        int n{};
        in >> file >> n;
        REQUIRE(file == name);
        REQUIRE(n == count);
        for (int j = 0; j < count; ++j) {
            std::string id;
            in >> id;
            REQUIRE(in.good());
            CAPTURE(id);
            if (name != "admission") {
                char local{};
                in >> local;
                Replay(local == 'D' ? D : S).run(in);
            }
        }
    }
    std::string extra;
    REQUIRE_FALSE(static_cast<bool>(in >> extra));
}

TEST_CASE("stream identifiers and sequence never roll over") { StreamFixture::wrap(); }
