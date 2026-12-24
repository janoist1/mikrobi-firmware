#include "synthetic_server.hpp"

#include <opus.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <optional>

#include "websocket.hpp"

namespace mikrobi::test {
namespace {
using wire::Sender;
constexpr unsigned rate_ms = 24;

// The vendored library is built without a heap, so the caller owns the state memory.
struct Memory {
    std::vector<std::max_align_t> bytes;
    void *reserve(int size) {
        bytes.assign(static_cast<std::size_t>(size) / sizeof(std::max_align_t) + 1, {});
        return bytes.data();
    }
    template <class Codec> Codec *as() { return reinterpret_cast<Codec *>(bytes.data()); }
};
} // namespace

struct SyntheticServer::State {
    explicit State(SyntheticServer &server) : self(server) {}

    SyntheticServer &self;
    WebSocketInput input;
    wire::Codec codec;
    wire::Streams streams{Sender::server};
    std::string sid;
    std::vector<std::string> cap_names;
    wire::Names caps;
    unsigned session = 0, settled = 0;
    std::string record_sid;
    std::uint32_t record_turn = 0;
    std::uint64_t now = 0;
    std::optional<std::uint64_t> end_us;

    std::uint32_t turn = 0, turns_seen = 0, playback = 0, ended_turn = 0;
    std::uint32_t upload = 0, packets = 0;
    bool capturing = false, replying = false, announced = false, waiting_drain = false;
    bool answered = false, greeting = false, own_cancel = false;
    unsigned reply_left = 0, sent_packets = 0, sent_samples = 0;
    std::uint64_t next_packet_us = 0, reply_at_us = 0, reported_us = 0;
    unsigned reported = 0; // Samples played, as of the last playout.
    bool ahead = false;    // Too much is on its way. Wait until the robot has played it.

    Memory encoder, decoder;
    std::uint64_t digest = 14695981039346656037ULL, samples = 0;
    int peak = 0;
    unsigned masks = 0;

    const TurnPlan &plan() const {
        const auto &turns = self.plan.turns;
        return turns[std::min<std::size_t>(turns_seen ? turns_seen - 1 : 0, turns.size() - 1)];
    }
    void violate(const std::string &what) { self.violations.push_back(what); }
    void log(const std::string &what) { self.trace.push_back(what); }

    void send(std::uint32_t for_turn, std::uint32_t stream, wire::Body body) {
        std::string text(wire::text_limit, '\0');
        std::size_t written = 0;
        const wire::Event event{sid, for_turn, stream, std::move(body)};
        const bool negotiates = std::holds_alternative<wire::Ack>(event.body);
        const wire::Context context{"sim", negotiates ? std::string_view{} : sid, &caps};
        if (codec.encode(Sender::server, context, event, text.data(), text.size(), written) !=
            wire::Status::accept) {
            violate("the synthetic server built an invalid message");
            return;
        }
        self.output += server_frame(true, text.substr(0, written));
    }

    void welcome(const wire::Event &event) {
        const auto *hello = std::get_if<wire::Hello>(&event.body);
        if (!hello) {
            return violate("expected hello");
        }
        using Greeting = Plan::Greeting;
        if (self.plan.greeting == Greeting::silent) {
            return;
        }
        if (self.plan.greeting == Greeting::policy || self.plan.greeting == Greeting::overload) {
            const bool busy = self.plan.greeting == Greeting::overload;
            self.output +=
                server_frame(true, busy ? R"({"type":"error","v":1,"code":"overload","fatal":true,)"
                                          R"("retry_ms":2000})"
                                        : R"({"type":"error","v":1,"code":"policy","fatal":true})");
            return;
        }
        if (self.plan.greeting == Greeting::broken) {
            return self.send_text(R"({"type":"hello_ack")");
        }
        accept(*hello);
    }

    void accept(const wire::Hello &hello) {
        const auto pick = [](const wire::Durations &offered, unsigned wanted) {
            return offered.contains(wanted) ? wanted : offered.items[0];
        };
        wire::Ack ack;
        ack.max_payload = 512;
        ack.up = pick(hello.up, self.plan.up_ms);
        ack.down = pick(hello.down, self.plan.down_ms);
        if (self.plan.greeting == Plan::Greeting::unknown_profile) {
            ack.up = 40;
        }
        cap_names.clear();
        for (std::size_t i = 0; i < hello.caps.size; ++i) {
            cap_names.emplace_back(hello.caps.items[i]);
        }
        caps = {};
        for (const auto &name : cap_names) {
            caps.items[caps.size++] = name;
        }
        ack.caps = caps;
        ack.resume_state = "fresh";
        std::string offered = "none";
        if (hello.resume) {
            const bool known = hello.resume->sid == record_sid && !record_sid.empty() &&
                               hello.resume->turn <= record_turn;
            ack.resume_state = known ? "context" : "expired";
            offered = std::to_string(hello.resume->turn);
        }
        log("hello up=" + std::to_string(ack.up) + " down=" + std::to_string(ack.down) +
            " resume=" + offered + " " + std::string(ack.resume_state));
        ++session;
        self.tools.clear();
        sid = "session-" + std::to_string(session);
        turn = playback = upload = packets = ended_turn = 0;
        capturing = replying = waiting_drain = false;
        end_us.reset();
        if (!streams.reset(ack)) {
            violate("profile");
        }
        send(0, 0, ack);
    }

    void open_turn(std::uint32_t number) {
        if (number != turn + 1) {
            violate("turn id");
        }
        turn = number;
        ++turns_seen;
        upload = 0;
        packets = 0;
        own_cancel = answered = greeting = false;
    }

    void listen(const wire::Event &event, const wire::ListenOpen &open) {
        if (open.origin != "wake") {
            open_turn(event.turn);
        } else if (event.turn != turn) {
            violate("listen_open without its wake");
        }
        if (streams.open(Sender::device, event.turn, event.stream, open.pre_samples,
                         open.mode == "manual") != wire::Status::accept) {
            violate("listen_open");
        }
        upload = event.stream;
        capturing = true;
        opus_decoder_init(static_cast<OpusDecoder *>(decoder.reserve(opus_decoder_get_size(1))),
                          16000, 1);
        log("listen_open " + std::string(open.origin) + " " + std::string(open.mode));
    }

    void close_upload(std::string_view who) {
        capturing = false;
        log("upload " + std::string(who) + " packets=" + std::to_string(packets));
        if (!plan().outcome.empty()) {
            ended_turn = turn;
            send(turn, 0, wire::TurnEnd{plan().outcome, plan().next});
        } else if (!plan().stalls) {
            wire::Transcript transcript{"synthetic", true};
            send(turn, 0, transcript);
            start_reply("answer");
        }
    }

    void start_reply(const char *kind) {
        send(turn, 0, wire::ReplyBegin{kind});
        replying = true;
        greeting = std::string_view(kind) == "greeting";
        answered = !plan().filler || greeting;
        begin_stream(answered ? kind : "filler", answered ? plan().reply_samples : 4800);
    }

    void begin_stream(const char *role, unsigned length) {
        playback += 2;
        if (streams.open(Sender::server, turn, playback) != wire::Status::accept) {
            violate("playback stream");
        }
        send(turn, playback, wire::MediaBegin{role});
        reply_left = length;
        sent_packets = sent_samples = 0;
        next_packet_us = reported_us = now;
        reported = 0;
        waiting_drain = ahead = false;
        auto *state = static_cast<OpusEncoder *>(encoder.reserve(opus_encoder_get_size(1)));
        opus_encoder_init(state, 24000, 1, OPUS_APPLICATION_AUDIO);
        opus_encoder_ctl(state, OPUS_SET_BITRATE(24000));
    }

    void send_packet() {
        const unsigned frame = down_ms() * rate_ms;
        std::array<opus_int16, 1440> pcm{};
        const unsigned valid = std::min(frame, reply_left);
        for (unsigned i = 0; i < valid; ++i) {
            const double phase = 2.0 * 3.14159265358979 * 440.0 * (sent_samples + i) / 24000.0;
            pcm[i] = static_cast<opus_int16>(8000.0 * std::sin(phase));
        }
        std::array<unsigned char, 512> payload{};
        const int bytes =
            opus_encode(encoder.as<OpusEncoder>(), pcm.data(), static_cast<int>(frame),
                        payload.data(), static_cast<int>(payload.size()));
        const auto gap = plan().gap_after && sent_packets >= plan().gap_after ? 1U : 0U;
        wire::HeaderBytes header{};
        if (bytes <= 0 ||
            !wire::write_header({playback, sent_packets + gap, sent_samples, valid < frame},
                                header)) {
            return violate("reply packet");
        }
        const bool bad = plan().bad_after && sent_packets >= plan().bad_after;
        payload[0] ^= bad ? 0x18U : 0U; // The configuration in the Opus TOC byte.
        std::string message(header.begin(), header.end());
        message.append(reinterpret_cast<const char *>(payload.data()),
                       static_cast<std::size_t>(bytes));
        wire::Frame ignored;
        if (!gap && !bad &&
            streams.packet(Sender::server, message, ignored) != wire::Status::accept) {
            violate("reply packet order");
        }
        self.output += server_frame(false, message);
        ++sent_packets;
        sent_samples += valid;
        reply_left -= valid;
        // Two packets prime the robot, then media time paces the rest.
        next_packet_us += sent_packets < 3 || plan().floods ? 0 : down_ms() * 1000U;
    }

    unsigned down_ms() const { return negotiated_down; }
    unsigned negotiated_down = 20;

    // As the real server: the robot may hold 240 ms, and a playout vouches for 295 ms of playback.
    bool paused() {
        const auto played =
            reported + std::min<std::uint64_t>(now - reported_us, 295'000) * 24 / 1000;
        const auto left = sent_samples - std::min<std::uint64_t>(sent_samples, played);
        const auto frame = std::uint64_t{down_ms()} * rate_ms;
        if (left + frame > 240 * rate_ms) {
            ahead = true;
        } else if (ahead && left <= frame) {
            ahead = false;
            next_packet_us = now;
        }
        return ahead;
    }

    void reply() {
        if (!replying || waiting_drain || now < next_packet_us) {
            return;
        }
        if (reply_left && !plan().floods && paused()) {
            return;
        }
        if (plan().cancel_after && sent_packets >= plan().cancel_after && !own_cancel) {
            return cancel();
        }
        if (reply_left) {
            return send_packet();
        }
        const wire::MediaEnd end{sent_packets, sent_samples};
        const bool gap = plan().gap_after && sent_packets > plan().gap_after; // Not recorded.
        if (!gap && streams.end(turn, playback, end) != wire::Status::accept) {
            violate("media_end");
        }
        send(turn, playback, end);
        waiting_drain = true;
    }

    void cancel() {
        own_cancel = true;
        replying = capturing = false;
        streams.fence();
        send(turn, 0, wire::Cancel{"superseded"});
    }

    void drained(const wire::Playout &report) {
        if (report.played != sent_samples) {
            violate("drained before the end");
        }
        log("drained played=" + std::to_string(report.played));
        if (!answered) {
            answered = true;
            begin_stream("answer", plan().reply_samples);
            return;
        }
        replying = false;
        end_us = now + plan().end_after_ms * std::uint64_t{1000};
        end_turn();
    }

    void end_turn() {
        if (end_us && now >= *end_us) {
            end_us.reset();
            ended_turn = turn;
            send(turn, 0, wire::TurnEnd{"ok", plan().next});
        }
    }

    void cancel_by_robot(const wire::Cancel &request) {
        log("cancel " + std::string(request.reason));
        streams.fence();
        replying = capturing = false;
        end_us.reset();
        if (plan().settles) {
            ++settled;
            ended_turn = turn;
            send(turn, 0, wire::Cancelled{});
        }
    }

    void control(const std::string &text) {
        wire::Event event;
        const wire::Context context{"sim", sid, sid.empty() ? nullptr : &caps};
        if (codec.decode(Sender::device, context, text, event) != wire::Status::accept) {
            return violate("control message");
        }
        if (sid.empty()) {
            welcome(event);
            if (const auto *hello = std::get_if<wire::Hello>(&event.body)) {
                negotiated_down = hello->down.contains(self.plan.down_ms) ? self.plan.down_ms
                                                                          : hello->down.items[0];
            }
            return;
        }
        if (const auto *wake = std::get_if<wire::WakeEvent>(&event.body)) {
            open_turn(event.turn);
            log(std::string("wake ") + std::string(wake->source) +
                (wake->greeting ? " greeting" : ""));
            if (wake->greeting) {
                start_reply("greeting");
            }
        } else if (const auto *open = std::get_if<wire::ListenOpen>(&event.body)) {
            listen(event, *open);
        } else if (const auto *close = std::get_if<wire::ListenClose>(&event.body)) {
            stop(event, *close);
        } else if (const auto *report = std::get_if<wire::Playout>(&event.body)) {
            const auto status = streams.playout(event.turn, event.stream, *report);
            if (status == wire::Status::invalid_control) {
                violate("playout");
            } else if (status == wire::Status::accept) {
                reported = report->played;
                reported_us = now;
                if (report->drained) {
                    drained(*report);
                }
            }
        } else if (const auto *request = std::get_if<wire::Cancel>(&event.body)) {
            cancel_by_robot(*request);
        } else if (const auto *answer = std::get_if<wire::Cancelled>(&event.body)) {
            log("cancelled stream=" + std::to_string(answer->playback_stream));
            ended_turn = turn;
            if (!streams.valid_report(event.turn, *answer, true)) {
                violate("cancelled counts");
            }
        } else if (const auto *error = std::get_if<wire::Error>(&event.body)) {
            log("error " + std::string(error->code) + (event.turn ? " turn" : ""));
        } else if (const auto *offer = std::get_if<wire::Capabilities>(&event.body)) {
            const auto &names = offer->tools;
            self.tools.assign(names.items.begin(), names.items.begin() + names.size);
        } else if (const auto *result = std::get_if<wire::Result>(&event.body)) {
            self.results.push_back(std::string(result->id) + " " + std::string(result->status) +
                                   (result->data ? " " + std::string(result->data->json) : ""));
        } else if (const auto *bye = std::get_if<wire::Goodbye>(&event.body)) {
            log("goodbye " + std::string(bye->reason));
        } else {
            violate("unexpected message");
        }
    }

    void stop(const wire::Event &event, const wire::ListenClose &close) {
        const auto status = streams.close(Sender::device, event.turn, event.stream, close);
        if (status == wire::Status::accept) {
            log("listen_close " + std::string(close.reason));
            close_upload("device");
        } else if (status != wire::Status::discard) {
            violate("listen_close");
        }
    }

    void media(const std::string &bytes) {
        wire::Frame frame;
        const auto status = streams.packet(Sender::device, bytes, frame);
        if (status != wire::Status::accept) {
            if (status != wire::Status::discard) {
                violate("upload packet");
            }
            ++self.late_packets;
            return;
        }
        ++packets;
        digest = std::accumulate(bytes.begin(), bytes.end(), digest, [](std::uint64_t sum, char c) {
            return (sum ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
        });
        std::array<opus_int16, 960> pcm{};
        const auto *payload = reinterpret_cast<const unsigned char *>(bytes.data());
        const int decoded = opus_decode(decoder.as<OpusDecoder>(), payload + wire::header_bytes,
                                        static_cast<int>(bytes.size() - wire::header_bytes),
                                        pcm.data(), pcm.size(), 0);
        if (decoded != static_cast<int>(frame.samples)) {
            return violate("upload payload");
        }
        samples += frame.samples;
        const auto [low, high] = std::minmax_element(pcm.begin(), pcm.end());
        peak = std::max({peak, -int{*low}, int{*high}});
        // A padded frame is not committed before the listen_close that must follow it.
        if (capturing && !frame.header.final && plan().endpoint_after &&
            packets >= plan().endpoint_after) {
            endpoint();
        }
    }

    void endpoint() {
        const auto boundary = streams.boundary(Sender::device);
        wire::ListenClose close{plan().timeout ? "timeout" : "endpoint", boundary.packets,
                                boundary.samples};
        if (plan().bad_endpoint) {
            close.packets += 500;
        } else if (streams.close(Sender::server, turn, upload, close) != wire::Status::accept) {
            violate("endpoint");
        }
        send(turn, upload, close);
        close_upload("server");
    }
};

SyntheticServer::SyntheticServer(Plan first)
    : plan(std::move(first)), state_(std::make_unique<State>(*this)) {}
SyntheticServer::~SyntheticServer() = default;

void SyntheticServer::connected() {
    output.clear();
    closing = false;
    state_->input = {};
    state_->sid.clear();
}

void SyntheticServer::disconnected() {
    if (!state_->sid.empty()) {
        state_->record_sid = state_->sid;
        state_->record_turn = state_->ended_turn;
        state_->sid.clear();
        trace.emplace_back("disconnected");
    }
    state_->capturing = state_->replying = false;
}

void SyntheticServer::receive(std::string_view bytes, std::uint64_t now_us) {
    auto &state = *state_;
    state.now = now_us;
    state.input.buffer.append(bytes);
    if (!state.input.upgraded) {
        const auto answer = state.input.upgrade();
        if (!answer) {
            return;
        }
        if (plan.greeting == Plan::Greeting::no_upgrade) {
            output += "HTTP/1.1 " + plan.refusal + "\r\nContent-Length: 0\r\n\r\n";
            return;
        }
        output += *answer;
    }
    while (auto frame = state.input.next()) {
        state.masks += frame->masked ? 1U : 0U;
        if (!frame->masked) {
            violations.emplace_back("unmasked frame");
        }
        if (frame->opcode == 1) {
            state.control(frame->payload);
        } else if (frame->opcode == 2) {
            state.media(frame->payload);
        } else if (frame->opcode == 9) {
            output += control_frame(10, frame->payload);
        } else if (frame->opcode == 8) {
            const auto code = frame->payload.size() < 2
                                  ? 0
                                  : static_cast<unsigned char>(frame->payload[0]) * 256 +
                                        static_cast<unsigned char>(frame->payload[1]);
            trace.push_back("close " + std::to_string(code));
            if (plan.answers_close) {
                output += control_frame(8, frame->payload);
                closing = true;
            }
        }
    }
}

void SyntheticServer::step(std::uint64_t now_us) {
    state_->now = now_us;
    if (!state_->sid.empty()) {
        state_->reply();
        state_->end_turn();
    }
}

void SyntheticServer::call(const std::string &id, const std::string &name, const std::string &args,
                           std::uint32_t ttl_ms) {
    state_->send(0, 0, wire::Call{id, name, {args}, ttl_ms});
}

void SyntheticServer::send_text(const std::string &text) { output += server_frame(true, text); }

void SyntheticServer::begin_silent_reply() {
    state_->start_reply("answer");
    state_->replying = false;
}

void SyntheticServer::cancel_turn() {
    if (state_->turn != 0 && state_->turn != state_->ended_turn) {
        state_->cancel();
    }
}

std::uint64_t SyntheticServer::upload_digest() const { return state_->digest; }
std::uint64_t SyntheticServer::upload_samples() const { return state_->samples; }
double SyntheticServer::upload_peak() const { return state_->peak / 32768.0; }
unsigned SyntheticServer::sessions() const { return state_->session; }
unsigned SyntheticServer::settled() const { return state_->settled; }
unsigned SyntheticServer::masked_keys() const { return state_->masks; }

} // namespace mikrobi::test
