#include "mikrobi/wire/streams.hpp"
#include <cstring>
#include <doctest.h>
#include <string>

using namespace mikrobi::wire;
constexpr Sender D = Sender::device, S = Sender::server;
const Names caps{{"half_duplex", "cancel", "playout", "silence", "tools", "jobs"}, 6};
const Context live{"sim", "s1", &caps};
const Ack profile{0, 512, 20, 60, caps, "fresh", 0};

TEST_CASE("bounded JSON validates ignored values and decoded names") {
    Codec codec;
    Event e;
    const auto check = [&](Text extra) {
        return codec.decode(
            D, live,
            std::string(R"({"v":1,"type":"goodbye","sid":"s1","reason":"idle","x":)") +
                std::string(extra) + "}",
            e);
    };
    for (Text bad : {R"({"a":0,"\u0061":1})", R"("\udc00")", R"("\ud800")", R"("\u0xx0")", "1e309",
                     "1.7976931348623159e308", "1.", ".1", "-", "01", "1e-", "[1,]", "{\"\":0,}",
                     "\"\xc0\xaf\"", "\"\xed\xa0\x80\"", "\"\xf4\x90\x80\x80\"", "\"\xe0\x80\x80\"",
                     "\"\xf0\x80\x80\x80\""}) {
        CHECK(check(bad) != Status::accept);
        CHECK(std::holds_alternative<std::monostate>(e.body));
    }
    for (Text good : {"1.7976931348623157e308", "1e-9999", "-0.01", "true", "null", "[[],{}]",
                      R"("\ud83d\ude00")"}) {
        CHECK(check(good) == Status::accept);
    }
    const std::string prefix = "\"" + std::string(2046, 'z') + "\\u00e9";
    CHECK(check(prefix + "\"") == Status::accept);
    CHECK(check(prefix + "z\"") == Status::too_large);
    CHECK(check("{" + prefix + "z\":0}") == Status::too_large);
    const Text overflow =
        R"({"type":"cancel","v":1,"sid":"s1","turn":4294967297,"reason":"button"})";
    CHECK(codec.decode(D, live, overflow, e) == Status::invalid_control);
    const Text maximum =
        R"({"type":"cancel","v":1,"sid":"s1","turn":4294967295,"reason":"button"})";
    CHECK(codec.decode(D, live, maximum, e) == Status::accept);
    CHECK(e.turn == UINT32_MAX);
    const std::string truncated = std::string(text_limit - 4, ' ') + "{\"ab";
    CHECK(codec.decode(D, live, truncated, e) == Status::invalid_control);
    std::string raw = "{";
    for (int i = 0; i < 900; ++i) {
        raw += "\"" + std::to_string(i) + "\":0,";
    }
    CHECK(check(raw + "\"q\":0}") == Status::accept);
    CHECK(check(raw + "\"0\":1}") == Status::invalid_control);
}

TEST_CASE("typed control writer preserves values and fails closed") {
    Codec reader, writer;
    Event e;
    std::array<char, text_limit> buf{};
    std::size_t n = 1;
    const Text value{"a\0\"\\\n\xc3\xa9", 7};
    Event original{"s1", 5, 0, Transcript{value, true}};
    CHECK(writer.encode(S, live, original, buf.data(), 4, n) == Status::capacity);
    CHECK(n == 0);
    REQUIRE(writer.encode(S, live, original, buf.data(), buf.size(), n) == Status::accept);
    REQUIRE(reader.decode(S, live, {buf.data(), n}, e) == Status::accept);
    CHECK(static_cast<bool>(std::get<Transcript>(e.body).text == value));
    CHECK(e.turn == 5);
    CHECK(writer.encode(D, live, original, buf.data(), buf.size(), n) == Status::invalid_control);
    CHECK(n == 0);
    original.body = Transcript{std::string_view("\xc0"), false};
    CHECK(writer.encode(S, live, original, buf.data(), buf.size(), n) != Status::accept);
    original.body = Call{"a", "status", {R"({},"injected":{})"}, 1};
    CHECK(writer.encode(S, live, original, buf.data(), buf.size(), n) == Status::invalid_control);
    original.body = Health{9007199254740992ULL, {"{}"}};
    original.turn = 0;
    CHECK(writer.encode(D, live, original, buf.data(), buf.size(), n) == Status::invalid_control);
    CHECK(reader.decode(S, live,
                        R"({"v":1,"sid":"s1","type":"goodbye","reason":"idle","turn":"ignore"})",
                        e) == Status::accept);
    CHECK(e.turn == 0);
    CHECK(terminal(e));
    CHECK(reader.decode(S, live, R"({"v":1,"sid":"s1","type":"error","code":"busy","fatal":false})",
                        e) == Status::accept);
    CHECK_FALSE(terminal(e));
    const std::string lines(2048, '\n');
    original.body = Transcript{lines, true};
    original.turn = 1;
    REQUIRE(writer.encode(S, live, original, buf.data(), buf.size(), n) == Status::accept);
    REQUIRE(reader.decode(S, live, {buf.data(), n}, e) == Status::accept);
    CHECK(static_cast<bool>(std::get<Transcript>(e.body).text == lines));
}

TEST_CASE("hello confirmation binds offers to the new socket") {
    Hello hello;
    hello.board = "sim";
    hello.build = "b1";
    hello.caps = caps;
    hello.caps.items[hello.caps.size++] = "resume";
    hello.resume = Resume{"old", 4, {}};
    Ack selected;
    REQUIRE(select(hello, {0, 512, {{60, 20}, 2}, hello.caps}, true, selected) == Status::accept);
    CHECK(selected.up == 20);
    CHECK(selected.resume_state == "context");
    CHECK(confirm(hello, "old", selected) == Status::unsupported_profile);
    CHECK(confirm(hello, "new", selected) == Status::accept);
    selected.up = 40;
    CHECK(confirm(hello, "new", selected) == Status::unsupported_profile);
    selected.up = 60;
    selected.caps.items[3] = "overlap";
    CHECK(confirm(hello, "new", selected) == Status::unsupported_profile);
}

TEST_CASE("Opus framing checks VBR padding and all TOC families") {
    CHECK(opus_duration("\x42\x01xy", 20));
    CHECK(opus_duration("\x42\x01x", 20));
    CHECK(opus_duration(std::string("\x42\xfc\0", 3) + std::string(252, 'x'), 20));
    CHECK_FALSE(opus_duration(std::string("\x42\xfc\0", 3) + std::string(251, 'x'), 20));
    CHECK(opus_duration(std::string("\xdb\x43\xff\0", 4) + std::string(254, 'x'), 60));
    CHECK_FALSE(opus_duration("\x42\x02x", 20));
    CHECK_FALSE(opus_duration("\x42\xfc", 20));
    CHECK(opus_duration("\x63\x82\x01xy", 20));
    CHECK(opus_duration("\xdb\x43\x01xyzp", 60));
    CHECK_FALSE(opus_duration("\xdb\x43\xff", 60));
    CHECK_FALSE(opus_duration("\xdb\x43\x02p", 60));
    CHECK_FALSE(opus_duration("\xdb\x83\x04x", 60));
    CHECK(opus_duration("\x83\x08", 20));
    CHECK(opus_duration("\x78", 20));
    CHECK_FALSE(opus_duration("\x7c", 20));
    CHECK_FALSE(opus_duration("\xdb\x07", 60));
    CHECK_FALSE(opus_duration("\xdb", 60));
    CHECK_FALSE(opus_duration(std::string(1276, 'H'), 20));
}

std::string packet(Header h, Text payload = "H") {
    HeaderBytes b;
    REQUIRE(write_header(h, b));
    return std::string(reinterpret_cast<const char *>(b.data()), b.size()) + std::string(payload);
}
TEST_CASE("stream fences preserve parity and reset duplicate history") {
    Streams tracks(D);
    Frame out;
    REQUIRE(tracks.reset(profile));
    REQUIRE(tracks.open(D, 1, 1) == Status::accept);
    CHECK(tracks.open(S, 1, 2) == Status::invalid_control);
    CHECK(tracks.high(S) == 0);
    const auto first = packet({1, 0, 0, false});
    CHECK(tracks.packet(D, first, out) == Status::accept);
    CHECK(tracks.packet(D, first, out) == Status::discard);
    CHECK(tracks.packet(D, packet({1, 0, 0, false}, "Hx"), out) == Status::media_gap);
    CHECK(tracks.packet(D, first, out) == Status::discard);
    CHECK(tracks.packet(D, packet({1, 0, 0, false}, ""), out) == Status::discard);
    CHECK(tracks.open(S, 1, 2, 0, false, true) == Status::discard);
    CHECK(tracks.lookup(S, 2) == Status::discard);
    CHECK(tracks.lookup(S, 4) == Status::invalid_control);
    CHECK(tracks.open(D, 2, 3) == Status::accept);
    CHECK(tracks.packet(D, first, out) == Status::discard);
    CHECK(tracks.reset(profile));
    REQUIRE(tracks.open(D, 1, 1) == Status::accept);
    CHECK(tracks.packet(D, first, out) == Status::accept);
    CHECK(tracks.packet(D, packet({1, 1, 320, true}), out) == Status::accept);
    CHECK(tracks.boundary(D).samples == 320);
    CHECK(tracks.silence(1, 1, {320, 320}) == Status::invalid_control);
    CHECK(tracks.close(S, 1, 1, {"timeout", 1, 320}) == Status::accept);
    CHECK(tracks.boundary(D).packets == 1);
    CHECK(tracks.close(D, 1, 1, {"limit", 2, 640}) == Status::invalid_control);
    CHECK(tracks.close(D, 1, 1, {"limit", 2, 321}) == Status::discard);
}

TEST_CASE("silence ledger saturation preserves committed prefixes") {
    Streams tracks(D);
    REQUIRE(tracks.reset(profile));
    REQUIRE(tracks.open(D, 1, 1) == Status::accept);
    for (Count i = 0; i < 64; i++) {
        REQUIRE(tracks.silence(1, 1, {i * 640, 640}) == Status::accept);
    }
    CHECK(tracks.check_silence(1, 1, {40960, 320}) == Status::capacity);
    CHECK(tracks.silence(1, 1, {40960, 320}) == Status::capacity);
    CHECK(tracks.boundary(D).samples == 40960);
    Frame frame;
    CHECK(tracks.packet(D, packet({1, 0, 40960, false}), frame) == Status::accept);
    CHECK(tracks.close(S, 1, 1, {"timeout", 0, 320}) == Status::invalid_control);
    CHECK(tracks.close(S, 1, 1, {"timeout", 0, 640}) == Status::accept);
}

TEST_CASE("a packet check answers like the packet and leaves no trace") {
    Streams tracks(D);
    REQUIRE(tracks.reset(profile));
    REQUIRE(tracks.open(D, 1, 1) == Status::accept);
    Header header;
    Frame frame;
    const auto first = packet({1, 0, 0, false}), next = packet({1, 1, 320, false});
    auto invalid = next;
    invalid[header_bytes] ^= 0x18; // Another duration.
    REQUIRE(tracks.packet(D, first, frame) == Status::accept);
    CHECK(tracks.check_packet(D, packet({1, 2, 640, false}), header) == Status::media_gap);
    CHECK(tracks.check_packet(D, packet({1, 0, 320, false}), header) == Status::media_gap);
    CHECK(tracks.check_packet(D, packet({3, 0, 0, false}), header) == Status::invalid_media);
    CHECK(tracks.check_packet(D, invalid, header) == Status::invalid_media);
    CHECK(tracks.check_packet(D, first, header) == Status::discard);
    CHECK(tracks.check_packet(D, next, header) == Status::accept);
    CHECK(header.seq == 1);
    CHECK(tracks.check_packet(D, next, header) == Status::accept);
    CHECK(tracks.packet(D, next, frame) == Status::accept);
    CHECK(tracks.check_packet(D, next, header) == Status::discard);
}

TEST_CASE("negotiation and terminal errors cannot cross sessions") {
    Codec codec;
    std::array<char, text_limit> out{};
    std::size_t written{};
    Event e;
    Hello offer;
    offer.board = "sim";
    offer.build = "b1";
    Event event{{}, 0, 0, offer};
    const Context negotiating{"sim", {}};
    CHECK(codec.encode(D, {}, event, out.data(), out.size(), written) == Status::policy);
    REQUIRE(codec.encode(D, negotiating, event, out.data(), out.size(), written) == Status::accept);
    const Text expected =
        R"({"type":"hello","v":1,"minor":0,"board":"sim","build":"b1","up":[20,60],"down":[20,60],"max_payload":512,"caps":["half_duplex","cancel","playout"]})";
    CHECK(static_cast<bool>(Text(out.data(), written) == expected));
    REQUIRE(codec.decode(D, negotiating, expected, e) == Status::accept);
    CHECK(codec.decode(D, live, expected, e) == Status::invalid_control);
    const Text refusal = R"({"type":"error","v":1,"code":"unsupported_profile","fatal":true})";
    CHECK(codec.decode(D, negotiating, refusal, e) == Status::invalid_control);
    CHECK(codec.decode(D, live, refusal, e) == Status::invalid_control);
    Context pending = live;
    pending.awaiting_confirmation = true;
    REQUIRE(codec.decode(D, pending, refusal, e) == Status::accept);
    CHECK(terminal(e));
    CHECK(codec.decode(S, pending, refusal, e) == Status::invalid_control);
    CHECK(codec.decode(S, negotiating, refusal, e) == Status::accept);
    CHECK(codec.decode(D, live, R"({"type":"goodbye","v":0,"sid":"s1","reason":"idle"})", e) ==
          Status::unsupported_profile);
}

TEST_CASE("service fields enforce caps and opaque object boundaries") {
    Codec reader, writer;
    Event e;
    std::array<char, text_limit> out{};
    std::size_t n{};
    auto emit = [&](Sender from, const Event &event) {
        auto status = writer.encode(from, live, event, out.data(), out.size(), n);
        if (status == Status::accept) {
            REQUIRE(reader.decode(from, live, {out.data(), n}, e) == Status::accept);
        } else {
            CHECK(n == 0);
        }
        return status;
    };
    Event service{"s1", 1, 0, Call{"a", "volume", {"{}"}, 30000}};
    CHECK(emit(S, service) == Status::accept);
    CHECK(reader.decode(S, {"sim", "s1"}, {out.data(), n}, e) == Status::invalid_control);
    std::get<Call>(service.body).ttl_ms++;
    CHECK(emit(S, service) == Status::invalid_control);
    service.body = Capabilities{0, {{"status", "status"}, 2}};
    CHECK(emit(D, service) == Status::invalid_control);
    service.body = Capabilities{1, {{"volume", "status"}, 2}};
    CHECK(emit(D, service) == Status::accept);
    service.body = Result{"a", "busy", Object{R"({"x":[[[[[[0]]]]]]})"}};
    CHECK(emit(D, service) == Status::accept);
    service.body = Result{"a", "busy", Object{R"({"x":[[[[[[[0]]]]]]]})"}};
    CHECK(emit(D, service) == Status::too_large);
    service.body = Job{"a", "done", UINT32_MAX, 100, "ok"};
    CHECK(emit(S, service) == Status::accept);
    std::get<Job>(service.body).progress++;
    CHECK(emit(D, service) == Status::invalid_control);
    service.body = JobAck{"a", 1};
    CHECK(emit(D, service) == Status::accept);
    service.body = Notify{"departure", "a", {"{}"}};
    CHECK(emit(D, service) == Status::invalid_control);
    service.body = Notify{"job_done", "a", {"{}"}};
    CHECK(emit(D, service) == Status::accept);
    service.body = Timing{{R"({"device_tx_progress":604800000001})"}};
    CHECK(emit(D, service) == Status::accept);
    service.turn = 0;
    service.body = Health{9007199254740991ULL, {R"({"device_tx_progress":1})"}};
    CHECK(emit(D, service) == Status::invalid_control);
}

TEST_CASE("exclusive boundaries survive rejected media and late reports") {
    Streams tracks(D);
    REQUIRE(tracks.reset(profile));
    REQUIRE(tracks.open(S, 1, 2) == Status::accept);
    Frame frame;
    CHECK(tracks.packet(S, packet({2, 0, 0, false}), frame) == Status::invalid_media);
    const auto padded = packet({2, 0, 0, true}, "X");
    REQUIRE(tracks.packet(S, padded, frame) == Status::accept);
    CHECK(tracks.packet(S, padded, frame) == Status::discard);
    CHECK(tracks.end(1, 2, {1, 1440}) == Status::invalid_control);
    CHECK(tracks.end(1, 2, {1, 1}) == Status::accept);
    CHECK(tracks.open(D, 2, 1) == Status::invalid_control);
    CHECK(tracks.playout(1, 2, {1, 2, 0, 0, true}) == Status::invalid_control);
    CHECK(tracks.playout(1, 2, {1, 1, 0, 0, true}) == Status::accept);
    CHECK(tracks.open(S, 1, 4) == Status::accept);
    CHECK(tracks.end(1, 2, {1, 1}) == Status::discard);
    CHECK(tracks.playout(1, 2, {1, 1, 0, 0, true}) == Status::discard);
    CHECK_FALSE(tracks.valid_report(1, {2, 1}, false));
    CHECK(tracks.valid_report(1, {2, 1}, true));
    tracks.fence();
    CHECK(tracks.packet(S, packet({4, 0, 0, false}, "X"), frame) == Status::discard);
    CHECK(tracks.open(D, 2, 1) == Status::accept);
    CHECK(tracks.close(D, 1, 1, {"limit", 0, 0}) == Status::invalid_control);
    CHECK(tracks.close(D, 2, 1, {"limit", 0, 0}) == Status::accept);
    CHECK(tracks.close(D, 2, 1, {"stop", 0, 0}) == Status::invalid_control);
    tracks.fence();
    CHECK(tracks.close(S, 2, 1, {"timeout", 0, 0}) == Status::discard);
    REQUIRE(tracks.reset(profile));
    REQUIRE(tracks.open(D, 1, 1) == Status::accept);
    Ack invalid = profile;
    invalid.down = 10;
    CHECK_FALSE(tracks.reset(invalid));
    CHECK(tracks.packet(D, packet({1, 0, 0, false}), frame) == Status::invalid_control);
    REQUIRE(tracks.reset(profile));
    CHECK(tracks.high(D) == 0);
}
