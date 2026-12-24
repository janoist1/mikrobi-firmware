#include <doctest.h>

#include <map>
#include <memory>
#include <string>

#include "mikrobi/wire/manifest.hpp"

using namespace mikrobi;

namespace {
using Members = std::map<std::string, std::string>;
Members good() {
    return {{"id", "\"rel-7\""},
            {"board", "\"t25s\""},
            {"layout", "\"dual\""},
            {"build_id", "\"b2\""},
            {"size", "3670016"},
            {"sha256", "\"" + std::string(62, '0') + "af\""},
            {"image_format", "\"esp-app\""},
            {"bootloader", "\"rollback\""},
            {"app", "\"app2\""},
            {"pack", "\"pack1\""},
            {"store", "\"store1\""},
            {"range", "false"},
            {"selection", "4294967295"}};
}
std::string text(const Members &members) {
    std::string out = "{";
    for (const auto &[name, value] : members) {
        out += (out.size() > 1 ? ",\"" : "\"") + name + "\":" + value;
    }
    return out + "}";
}
} // namespace

TEST_CASE("a manifest needs every member of services v1.0 and ignores others") {
    auto reader = std::make_unique<wire::ManifestReader>();
    wire::Manifest out;
    auto members = good();
    members["later"] = R"({"nested":[1,{"size":5}]})";
    const auto whole = text(members);
    REQUIRE(reader->read(whole, out));
    CHECK(out.id == "rel-7");
    CHECK(out.board == "t25s");
    CHECK(out.store == "store1");
    CHECK(out.size == 3670016);
    CHECK(out.selection == UINT32_MAX);
    CHECK(out.digest[30] == 0);
    CHECK(out.digest[31] == 0xAF);

    for (const auto &member : good()) {
        CAPTURE(member.first);
        auto less = good();
        less.erase(member.first);
        const auto input = text(less);
        CHECK_FALSE(reader->read(input, out));
    }
    const std::pair<const char *, std::string> wrong[] = {
        {"id", "\"../x\""},
        {"id", "\"" + std::string(65, 'a') + "\""},
        {"id", "\"\""},
        {"board", "7"},
        {"size", "0"},
        {"size", "3670017"},
        {"size", "3.5"},
        {"size", "\"3\""},
        {"sha256", "\"" + std::string(64, 'A') + "\""},
        {"sha256", "\"" + std::string(63, 'a') + "\""},
        {"image_format", "\"raw\""},
        {"range", "true"},
        {"range", "\"false\""},
        {"selection", "4294967296"},
        {"selection", "-1"}};
    for (const auto &member : wrong) {
        CAPTURE(member.first);
        CAPTURE(member.second);
        auto bad = good();
        bad[member.first] = member.second;
        const auto input = text(bad);
        CHECK_FALSE(reader->read(input, out));
    }
    for (const std::string &input :
         {std::string(), std::string("[]"), whole.substr(0, whole.size() - 1), whole + "x",
          "{\"id\":\"a\"," + whole.substr(1)}) {
        CHECK_FALSE(reader->read(input, out));
    }
}
