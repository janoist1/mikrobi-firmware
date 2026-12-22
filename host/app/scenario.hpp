#ifndef MIKROBI_HOST_APP_SCENARIO_HPP
#define MIKROBI_HOST_APP_SCENARIO_HPP

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "track.hpp"

namespace mikrobi::app {

// One line of a scenario file: a command and its arguments. Empty lines and # comments are skipped.
//
//   wait online|listening|thinking|playing|idle|offline|said [timeout_ms]   default 60000
//                           playing: a reply was heard since the last start or wait
//   sleep MS [JITTER_MS]    jitter comes from the seeded generator
//   talk [CLIP]             press the talk button, then speak
//   wake [CLIP]             inject a wake (never a detector result), then speak
//   greet                   inject a wake that asks for a greeting
//   say CLIP                speak without touching the turn
//   finish | cancel | drop | quit
//
// CLIP is a name from the command line, see --clip.
struct Step {
    enum class Do : std::uint8_t {
        wait,
        sleep,
        talk,
        wake,
        greet,
        say,
        finish,
        cancel,
        drop,
        quit
    };
    enum class For : std::uint8_t { online, listening, thinking, playing, idle, offline, said };
    Do action{};
    For condition{};
    std::uint64_t ms = 0;
    std::uint64_t jitter_ms = 0;
    std::shared_ptr<const Clip> clip;
};

using Clips = std::map<std::string, std::shared_ptr<const Clip>>;

struct Scenario {
    std::vector<Step> steps;
    // The one-based line that could not be parsed, zero on success.
    std::size_t error_line = 0;
};
Scenario parse_scenario(const std::string &text, const Clips &clips);

} // namespace mikrobi::app

#endif
