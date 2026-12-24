#ifndef MIKROBI_HOST_APP_OPTIONS_HPP
#define MIKROBI_HOST_APP_OPTIONS_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "mikrobi/wire/event.hpp"
#include "scenario.hpp"

namespace mikrobi::app {

struct Options {
    std::string host; // The TLS name, checked against the certificate.
    std::uint16_t port = 0;
    std::string address; // Numeric. Empty for the loopback default of a local name.
    std::string ca_file;
    std::string credential_file; // Exactly one of these two.
    std::string credential_env;
    std::vector<std::pair<std::string, std::string>> clips; // Name and file.
    std::string scenario_file;
    wire::Durations up_ms{{20, 60}, 2};
    wire::Durations down_ms{{20, 60}, 2};
    std::optional<std::uint32_t> seed;
    std::uint32_t tail_ms = 200;
    std::uint64_t run_ms = 0;
    std::optional<std::uint8_t> battery;
    bool resume = true, follow = true, manual = false, events = false, help = false;
    bool staging = false; // Allow a server that is not on this machine.
    bool window = false, microphone = false, speaker = false;
    bool interactive() const noexcept { return window || microphone || speaker; }
};

extern const char *const usage_text;
// Every event name, report field and exit code, for the programs that read standard output.
extern const char *const output_text;

// Returns an empty string on success. Errors name the option, never its value.
std::string parse_options(const std::vector<std::string> &arguments, Options &out);

// The numeric address of the server: the given one, a numeric host, or loopback for localhost and
// names below it. Anything else is empty, because the robot never asks a resolver. So is an address
// beyond this machine without the staging flag.
std::string server_address(const Options &options);

// Everything a run reads from files and the environment. On failure `error` names what is wrong,
// without a path, a value or a system message.
struct Inputs {
    std::string error;
    std::vector<std::vector<std::uint8_t>> anchors; // DER.
    std::string bearer;
    std::vector<Step> steps;
};
Inputs load_inputs(const Options &options);

// One DER certificate or any number of PEM blocks. Empty if the text is damaged.
std::vector<std::vector<std::uint8_t>> parse_anchors(const std::vector<std::uint8_t> &file);

} // namespace mikrobi::app

#endif
