#include "../../components/wire/bindings.hpp"
#include "mikrobi/wire/streams.hpp"
#include <doctest.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>

namespace mikrobi::wire::binding {
namespace {
using Keys = std::set<Text>;
std::string array(const Keys &keys) {
    std::ostringstream result;
    result << '[';
    for (auto key : keys) {
        if (key != *keys.begin()) {
            result << ',';
        }
        result << '"' << key << '"';
    }
    result << ']';
    return result.str();
}
struct Members {
    Keys required{"type", "v"}, optional;
    void add(Text key, Presence rule) {
        if (rule == Presence::required) {
            required.insert(key);
        }
        if (rule == Presence::optional) {
            optional.insert(key);
        }
    }
    std::string json() const {
        return "{\"required\":" + array(required) + ",\"optional\":" + array(optional) + "}";
    }
};
struct Declaration {
    explicit Declaration(Sender sender) : from(sender) {}
    Sender from;
    std::map<Text, Members> rows;
    Members *row{};
    Body current;
    template <class T> T *message(Text name, Side side, Scope scope) {
        if (!permits(side, from)) {
            return nullptr;
        }
        REQUIRE(rows.count(name) == 0);
        row = &rows[name];
        row->add("sid", sid(scope));
        row->add("turn", turn(scope));
        row->add("stream", stream(scope));
        return &current.emplace<T>();
    }
    template <class T> void operator()(Text name, const T &) { row->required.insert(name); }
    template <class T> void optional(Text name, const T &) { row->optional.insert(name); }
    void report(const Cancelled &) {
        row->optional.insert("playback_stream");
        row->optional.insert("played");
    }
};

} // namespace
} // namespace mikrobi::wire::binding

using namespace mikrobi::wire;
using namespace mikrobi::wire::binding;
TEST_CASE("directional binding matches schema v1") {
    // controls.txt is the sorted required and optional projection of PR-028.
    std::ifstream reference(WIRE_CONTROLS);
    std::ofstream out(WIRE_EXPORT);
    REQUIRE(reference.good());
    REQUIRE(out.good());
    out << R"({"lang":"cpp","digest":")" << schema_digest << R"(","controls":{)";
    for (auto sender : {Sender::device, Sender::server}) {
        Declaration declaration(sender);
        fields(declaration, sender);
        const char side = sender == Sender::device ? 'D' : 'S';
        out << (side == 'D' ? "" : ",") << '"' << side << "\":{";
        for (const auto &[name, members] : declaration.rows) {
            char expected{};
            std::string type, keys;
            reference >> expected >> type >> keys;
            REQUIRE(expected == side);
            REQUIRE(type == name);
            CHECK(keys == members.json());
            if (name != declaration.rows.begin()->first) {
                out << ',';
            }
            out << '"' << name << "\":" << members.json();
        }
        out << '}';
    }
    std::string extra;
    CHECK_FALSE(static_cast<bool>(reference >> extra));
    out << R"(},"binary":{"byte_order":"big","header_bytes":)" << header_bytes << R"(,"cap_min":)"
        << cap_min << R"(,"cap_max":)" << cap_max << R"(,"fields":[
{"field":"kind","offset":0,"width":1,"minimum":1,"maximum":1},
{"field":"flags","offset":1,"width":1,"minimum":0,"maximum":1},
{"field":"reserved","offset":2,"width":2,"minimum":0,"maximum":0},
{"field":"stream","offset":4,"width":4,"minimum":1,"maximum":4294967295},
{"field":"seq","offset":8,"width":4,"minimum":0,"maximum":4294967294},
{"field":"sample","offset":12,"width":4,"minimum":0,"maximum":4294967295}],
"final_mask":1,"payload_min":1,"channels":1,"pcm_sample_bytes":2,"stream_step":2,
"directions":{"up":{"sender":"D","first_stream":1,"parity":1,"rate_hz":16000,
"samples":{"20":320,"40":640,"60":960}},
"down":{"sender":"S","first_stream":2,"parity":0,"rate_hz":24000,
"samples":{"20":480,"40":960,"60":1440}}}}})";
    out.close();
    CHECK(out.good());
    HeaderBytes actual;
    const HeaderBytes expected{1, 1, 0, 0, 1, 2, 3, 4, 0xff, 0xff, 0xff, 0xfe, 0x80, 0, 0, 1};
    REQUIRE(write_header({0x01020304, UINT32_MAX - 1, 0x80000001, true}, actual));
    CHECK(static_cast<bool>(actual == expected));
}
