#include <doctest.h>

#include "options.hpp"

using namespace mikrobi;
using namespace mikrobi::app;

namespace {
std::string parse(std::vector<std::string> extra, Options &options) {
    std::vector<std::string> arguments{"--server", "localhost:8443",   "--ca", "ca", "--scenario",
                                       "s",        "--credential-env", "NAME"};
    arguments.insert(arguments.end(), extra.begin(), extra.end());
    return parse_options(arguments, options);
}

std::string wav(std::uint32_t rate, unsigned channels, unsigned frames) {
    const auto number = [](std::uint32_t value, unsigned bytes) {
        std::string out;
        for (unsigned i = 0; i < bytes; ++i) {
            out.push_back(static_cast<char>(value >> (8U * i)));
        }
        return out;
    };
    const std::uint32_t size = frames * channels * 2;
    return "RIFF" + number(36 + size, 4) + "WAVEfmt " + number(16, 4) + number(1, 2) +
           number(channels, 2) + number(rate, 4) + number(rate * channels * 2, 4) +
           number(channels * 2, 2) + number(16, 2) + "data" + number(size, 4) +
           std::string(size, '\1');
}
Clip clip_of(const std::string &file) { return load_clip({file.begin(), file.end()}); }
} // namespace

TEST_CASE("options take durations in order of preference and limits at their edges") {
    Options options;
    CHECK(parse({"--up-ms", "60,20", "--down-ms", "40", "--seed", "9"}, options).empty());
    CHECK(options.up_ms.size == 2);
    CHECK(options.up_ms.items[0] == 60);
    CHECK(options.down_ms.items[0] == 40);
    CHECK(options.seed == 9);
    for (const auto *bad : {"", "20,", ",20", "20,20", "30", "80", "20,40,60,20", "20 ", "0"}) {
        CAPTURE(bad);
        Options ignored;
        CHECK_FALSE(parse({"--up-ms", bad}, ignored).empty());
    }
    for (const auto *bad : {"0", "-1", "4294967296", "1x"}) {
        CAPTURE(bad);
        Options ignored;
        CHECK_FALSE(parse({"--seed", bad}, ignored).empty());
    }
}

TEST_CASE("only loopback names and numeric addresses reach a socket") {
    const auto address = [](const std::string &host, const std::string &given,
                            bool staging = false) {
        Options options;
        options.staging = staging;
        options.host = host;
        options.address = given;
        return server_address(options);
    };
    CHECK(address("localhost", "") == "127.0.0.1");
    CHECK(address("robot.localhost", "") == "127.0.0.1");
    CHECK(address("127.0.0.1", "") == "127.0.0.1");
    CHECK(address("robot.test", "127.0.0.2") == "127.0.0.2");
    CHECK(address("robot.test", "").empty());
    CHECK(address("notlocalhost", "").empty());
    CHECK(address(".localhost", "").empty());
    CHECK(address("localhost", "robot.test").empty());
    CHECK(address("::1", "") == "::1");
    CHECK(address("robot.test", "192.0.2.1").empty());
    CHECK(address("192.0.2.1", "").empty());
    CHECK(address("robot.test", "2001:db8::1").empty());
    CHECK(address("robot.test", "128.0.0.1").empty());
    CHECK(address("robot.test", "192.0.2.1", true) == "192.0.2.1");
    CHECK(address("robot.test", "", true).empty()); // Still no resolver.
}

TEST_CASE("one credential source is required") {
    Options both;
    CHECK_FALSE(parse({"--credential-file", "f"}, both).empty());
}

TEST_CASE("anchors load from DER and from several PEM blocks, damage loads nothing") {
    const auto anchors = [](const std::string &text) {
        return parse_anchors({text.begin(), text.end()});
    };
    const std::string pem = "-----BEGIN CERTIFICATE-----\nAQID\n-----END CERTIFICATE-----\n";
    const std::string padded = "-----BEGIN CERTIFICATE-----\r\nAQ==\r\n-----END CERTIFICATE-----";
    CHECK(anchors("note\n" + pem + padded) ==
          std::vector<std::vector<std::uint8_t>>{{1, 2, 3}, {1}});
    CHECK(anchors("\x30\x01").size() == 1);
    CHECK(anchors("").empty());
    CHECK(anchors("-----BEGIN CERTIFICATE-----\nAQID\n").empty());
    CHECK(anchors("-----BEGIN CERTIFICATE-----\nAQ=D\n-----END CERTIFICATE-----").empty());
}

TEST_CASE("clips are mono 16 kHz WAV files") {
    CHECK(clip_of(wav(16000, 1, 320)).size() == 320);
    CHECK(clip_of(wav(24000, 1, 320)).empty());
    CHECK(clip_of(wav(16000, 1, 320).substr(0, 20)).empty());
    CHECK(clip_of("").empty());
}

TEST_CASE("a scenario names its first bad line") {
    const Clips clips{{"hi", std::make_shared<const Clip>(Clip(16))}};
    CHECK(parse_scenario("# comment\n\nwait online\nsleep 10 5\ntalk hi\nquit\n", clips)
              .steps.size() == 4);
    CHECK(parse_scenario("wait online\ntalk other\n", clips).error_line == 2);
    CHECK(parse_scenario("wait\n", clips).error_line == 1);
    CHECK(parse_scenario("wait forever\n", clips).error_line == 1);
    CHECK(parse_scenario("quit now\n", clips).error_line == 1);
    CHECK(parse_scenario("sleep\n", clips).error_line == 1);
    CHECK(parse_scenario("say\n", clips).error_line == 1);
    CHECK(parse_scenario("sleep 99999999999999999999\n", clips).error_line == 1);
}
