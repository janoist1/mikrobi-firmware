#include "options.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string_view>

namespace mikrobi::app {
namespace {
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t largest_file = 32U * 1024U * 1024U;

template <class Number>
bool number(const std::string &text, Number &out, Number least, Number most) {
    const auto *end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, out);
    return result.ec == std::errc{} && result.ptr == end && out >= least && out <= most;
}

bool durations(const std::string &text, wire::Durations &out) {
    out = {};
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = std::min(text.find(',', start), text.size());
        wire::Count ms = 0;
        if (out.size == out.items.size() ||
            !number(text.substr(start, end - start), ms, 20U, 60U) || ms % 20 != 0 ||
            out.contains(ms)) {
            return false;
        }
        out.items[out.size++] = ms;
        start = end + 1;
    }
    return true;
}

enum class Reach : std::uint8_t { none, loopback, remote }; // None for a name.
Reach reach_of(const std::string &address) {
    in_addr four{};
    in6_addr six{};
    if (inet_pton(AF_INET, address.c_str(), &four) == 1) {
        return ntohl(four.s_addr) >> 24U == 127 ? Reach::loopback : Reach::remote;
    }
    if (inet_pton(AF_INET6, address.c_str(), &six) == 1) {
        return IN6_IS_ADDR_LOOPBACK(&six) ? Reach::loopback : Reach::remote;
    }
    return Reach::none;
}

bool server(const std::string &text, Options &out) {
    const auto colon = text.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon > 253) {
        return false;
    }
    out.host = text.substr(0, colon);
    return number(text.substr(colon + 1), out.port, std::uint16_t{1}, std::uint16_t{65535});
}

bool named_file(const std::string &text, Options &out) {
    const auto equals = text.find('=');
    if (equals == std::string::npos || equals == 0) {
        return false;
    }
    out.clips.emplace_back(text.substr(0, equals), text.substr(equals + 1));
    return true;
}

bool flag(const std::string &name, Options &out) {
    const std::array<std::pair<const char *, bool *>, 8> set{{
        {"--manual", &out.manual},
        {"--events", &out.events},
        {"--staging", &out.staging},
        {"--window", &out.window},
        {"--microphone", &out.microphone},
        {"--speaker", &out.speaker},
        {"--help", &out.help},
        {"-h", &out.help},
    }};
    const auto found = std::find_if(set.begin(), set.end(),
                                    [&name](const auto &entry) { return name == entry.first; });
    if (found != set.end()) {
        *found->second = true;
        return true;
    }
    if (name == "--no-resume") {
        out.resume = false;
    } else if (name == "--no-follow") {
        out.follow = false;
    } else {
        return false;
    }
    return true;
}

enum class Taken : std::uint8_t { yes, bad, unknown };
Taken value(const std::string &name, const std::string &text, Options &out) {
    const std::array<std::pair<const char *, std::string *>, 5> files{{
        {"--address", &out.address},
        {"--ca", &out.ca_file},
        {"--credential-file", &out.credential_file},
        {"--credential-env", &out.credential_env},
        {"--scenario", &out.scenario_file},
    }};
    const auto found = std::find_if(files.begin(), files.end(),
                                    [&name](const auto &entry) { return name == entry.first; });
    bool good = false;
    if (found != files.end()) {
        *found->second = text;
        good = !text.empty();
    } else if (name == "--server") {
        good = server(text, out);
    } else if (name == "--clip") {
        good = named_file(text, out);
    } else if (name == "--up-ms") {
        good = durations(text, out.up_ms);
    } else if (name == "--down-ms") {
        good = durations(text, out.down_ms);
    } else if (name == "--seed") {
        std::uint32_t seed = 0;
        good = number(text, seed, 1U, 0x7ffffffeU);
        out.seed = seed;
    } else if (name == "--battery") {
        std::uint8_t percent = 0;
        good = number(text, percent, std::uint8_t{0}, std::uint8_t{100});
        out.battery = percent;
    } else if (name == "--tail-ms") {
        good = number(text, out.tail_ms, 0U, 2000U);
    } else if (name == "--time-limit-ms") {
        good = number(text, out.run_ms, std::uint64_t{1}, std::uint64_t{86'400'000});
    } else {
        return Taken::unknown;
    }
    return good ? Taken::yes : Taken::bad;
}

std::optional<Bytes> read_file(const std::string &path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file ? static_cast<std::streamoff>(file.tellg()) : -1;
    if (size <= 0 || static_cast<std::size_t>(size) > largest_file) {
        return std::nullopt;
    }
    file.seekg(0);
    Bytes bytes(static_cast<std::size_t>(size));
    file.read(reinterpret_cast<char *>(bytes.data()), size);
    return file ? std::optional<Bytes>(std::move(bytes)) : std::nullopt;
}

int base64_digit(char c) {
    constexpr std::string_view digits =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto at = digits.find(c);
    return at == std::string_view::npos ? -1 : static_cast<int>(at);
}

bool decode_base64(std::string_view text, Bytes &out) {
    std::uint32_t bits = 0;
    int held = 0;
    bool padded = false;
    for (const char c : text) {
        if (c == '\n' || c == '\r') {
            continue;
        }
        const int digit = base64_digit(c);
        padded = padded || c == '=';
        if (padded ? c != '=' : digit < 0) {
            return false;
        }
        if (!padded) {
            bits = (bits << 6U) | static_cast<std::uint32_t>(digit);
            held += 6;
        }
        if (held >= 8) {
            held -= 8;
            out.push_back(static_cast<std::uint8_t>(bits >> static_cast<unsigned>(held)));
        }
    }
    return !out.empty();
}

// Token68 without a scheme, as the socket client requires. One trailing line end is fine.
bool clean_bearer(std::string &text) {
    text.erase(
        std::find_if(text.begin(), text.end(), [](char c) { return c == '\r' || c == '\n'; }),
        text.end());
    return !text.empty() && text.size() <= 4096 &&
           std::all_of(text.begin(), text.end(), [](char c) {
               return base64_digit(c) >= 0 || c == '-' || c == '.' || c == '_' || c == '~' ||
                      c == '=';
           });
}

bool load_bearer(const Options &options, std::string &out) {
    if (!options.credential_env.empty()) {
        const char *text = std::getenv(options.credential_env.c_str());
        out = text ? text : "";
    } else if (const auto file = read_file(options.credential_file)) {
        out.assign(file->begin(), file->end());
    }
    return clean_bearer(out);
}

std::string load_scenario(const Options &options, std::vector<Step> &steps) {
    Clips clips;
    for (const auto &[name, path] : options.clips) {
        const auto file = read_file(path);
        auto clip = file ? load_clip(*file) : Clip{};
        if (clip.empty()) {
            return "clip is not a readable 16 kHz WAV file";
        }
        clips[name] = std::make_shared<const Clip>(std::move(clip));
    }
    if (options.scenario_file.empty()) {
        return {};
    }
    const auto file = read_file(options.scenario_file);
    if (!file) {
        return "scenario is not readable";
    }
    auto scenario = parse_scenario({file->begin(), file->end()}, clips);
    if (scenario.error_line != 0) {
        return "scenario line " + std::to_string(scenario.error_line) + " is not valid";
    }
    steps = std::move(scenario.steps);
    return steps.empty() ? "scenario is empty" : "";
}
} // namespace

const char *const usage_text =
    "mikrobi_sim --server HOST:PORT --ca FILE (--credential-file FILE | --credential-env NAME)\n"
    "\n"
    "  --address NUMERIC      where HOST lives, loopback for localhost\n"
    "  --staging              allow an approved staging server beyond this machine\n"
    "  --scenario FILE        steps to run, see host/app/scenario.hpp\n"
    "  --clip NAME=FILE       a 16 kHz WAV file that the scenario can speak, repeatable\n"
    "  --up-ms, --down-ms     acceptable frame durations, most preferred first (20,60)\n"
    "  --seed N               repeatable jitter, masks and backoff instead of host entropy\n"
    "  --tail-ms N            acoustic tail after playback (200)\n"
    "  --battery N            what the robot reports in percent, nothing without it\n"
    "  --time-limit-ms N      give up after this time\n"
    "  --manual               push to talk, only finish ends the capture\n"
    "  --no-resume            never offer the previous session\n"
    "  --no-follow            ignore the advice to listen again\n"
    "  --events               one JSON line per event on standard output\n"
    "  --window --speaker     SDL devices of an interactive build\n"
    "  --microphone           open the real microphone, nothing is recorded\n";

const char *const output_text =
    "\n"
    "Standard output has one JSON object per line. `type` is ready, event or report.\n"
    "\n"
    "ready    elapsed_us: the first session is negotiated\n"
    "event    at_us, name, turn, stream, value (zero where nothing is said here)\n"
    "  online               value 1 if the server resumed the previous session\n"
    "  offline              value: the last settled turn\n"
    "  talk, finish         a press that starts a turn or ends its capture\n"
    "  wake_scripted        an injected wake, never a detector result\n"
    "  step_ignored         value: the number of a scenario step without effect\n"
    "  listen_open          value: samples from before the opener\n"
    "  listen_stop          the robot ended the upload, value: samples\n"
    "  listen_closed        the server ended the upload, value: samples\n"
    "  speech_peak          the largest sample of the upload, full scale is 32768\n"
    "  speech_rms           its mean level\n"
    "  speech_clips         its samples at full scale\n"
    "  transcript, reply    a transcript came, a reply stream opened\n"
    "  play                 the first block of a reply reached the device\n"
    "  full                 a late burst waits in the socket until playback makes room\n"
    "  drained              the reply was played, value: samples\n"
    "  turn_ok, turn_empty, turn_busy, turn_expired, turn_failed\n"
    "                       the outcome of a turn, value: next, 0 idle, 1 listen, 2 sleep\n"
    "  cancel, fence, mute  the robot ends a turn, mute value: samples played\n"
    "  cancel_settled       the server confirmed that cancel\n"
    "  peer_cancel          the server cancelled the turn\n"
    "  speech_lost, retry_capture  the writer was too slow for the microphone\n"
    "  open_withdrawn       an opener never left, so the session starts again\n"
    "  tool_result          the answer to a call of the server, value: 1 if it is ok\n"
    "  error                a recoverable error of the server, value: retry_ms\n"
    "  eyes_*               the expression changed: neutral, attention, listening, thinking,\n"
    "                       buffering, speaking, sleeping, error. Sampled once per pass\n"
    "\n"
    "report   one at the end, counts over the whole run unless noted\n"
    "  exit_code, elapsed_us\n"
    "  steps_done, steps_ignored    scenario steps that ran, and those without effect\n"
    "  sessions, resumed, disconnects\n"
    "  uploads, packets_up, packets_down, transcripts, replies_sounded\n"
    "  turns_completed              outcome ok only\n"
    "  turns_empty, turns_busy, turns_expired, turns_failed   the other outcomes\n"
    "  turns_broken                 ended by a loss, a limit or a cancel that no user asked for\n"
    "  cancels, cancels_settled, peer_cancels, recoverable_errors\n"
    "  scripted_wakes, detector_wakes   no detector is linked, so the second is always 0\n"
    "  speech_lost, withdrawn_opens, transport_aborts, writer_overflows\n"
    "  last_close_code              the last close code that the robot decided\n"
    "  capture_gaps, underruns, played_samples\n"
    "  volume                       in percent, at the end\n"
    "  speech_gain, hold            the hearing at the end, in percent and in ms\n"
    "  played_digest                FNV-1a of the played PCM16, 16 hexadecimal digits\n"
    "\n"
    "exit     0 the scenario or the user ended the run, whatever became of its turns\n"
    "         2 usage, 3 setup, 4 denied, 5 timed out, 6 a port did not close\n";

std::string parse_options(const std::vector<std::string> &arguments, Options &out) {
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const auto &name = arguments[i];
        if (flag(name, out)) {
            continue;
        }
        const bool last = i + 1 == arguments.size();
        const auto taken = value(name, last ? std::string{} : arguments[i + 1], out);
        if (taken == Taken::unknown) {
            return "unknown option in position " + std::to_string(i + 1);
        }
        if (taken == Taken::bad) {
            return "bad or missing value for " + name;
        }
        ++i;
    }
    if (out.help) {
        return {};
    }
    if (out.host.empty() || out.ca_file.empty()) {
        return "--server and --ca are required";
    }
    if (out.credential_file.empty() == out.credential_env.empty()) {
        return "exactly one of --credential-file and --credential-env is required";
    }
    if (out.scenario_file.empty() && !out.window) {
        return "--scenario is required without --window";
    }
    if (server_address(out).empty()) {
        return "--server needs a loopback name or address, or --staging and a numeric --address";
    }
    return {};
}

std::string server_address(const Options &options) {
    const auto &chosen = options.address.empty() ? options.host : options.address;
    if (const auto reach = reach_of(chosen); reach != Reach::none) {
        return reach == Reach::loopback || options.staging ? chosen : "";
    }
    constexpr std::string_view local = "localhost", below = ".localhost";
    const auto &host = options.host;
    const bool loopback =
        host == local || (host.size() > below.size() &&
                          host.compare(host.size() - below.size(), below.size(), below) == 0);
    return options.address.empty() && loopback ? "127.0.0.1" : "";
}

std::vector<Bytes> parse_anchors(const Bytes &file) {
    constexpr std::string_view begin = "-----BEGIN CERTIFICATE-----";
    constexpr std::string_view end = "-----END CERTIFICATE-----";
    const std::string_view text(reinterpret_cast<const char *>(file.data()), file.size());
    std::vector<Bytes> anchors;
    auto at = text.find(begin);
    if (at == std::string_view::npos) {
        return file.empty() ? anchors : std::vector<Bytes>{file};
    }
    while (at != std::string_view::npos) {
        at += begin.size();
        const auto stop = text.find(end, at);
        Bytes der;
        if (stop == std::string_view::npos || !decode_base64(text.substr(at, stop - at), der)) {
            return {};
        }
        anchors.push_back(std::move(der));
        at = text.find(begin, stop);
    }
    return anchors;
}

Inputs load_inputs(const Options &options) {
    Inputs inputs;
    if (const auto file = read_file(options.ca_file)) {
        inputs.anchors = parse_anchors(*file);
    }
    if (inputs.anchors.empty()) {
        inputs.error = "CA file is not readable";
    } else if (!load_bearer(options, inputs.bearer)) {
        inputs.error = "credential is missing or not a bearer token";
    } else {
        inputs.error = load_scenario(options, inputs.steps);
    }
    return inputs;
}

} // namespace mikrobi::app
