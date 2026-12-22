#ifndef MIKROBI_HARNESS_SCENARIO_HPP
#define MIKROBI_HARNESS_SCENARIO_HPP

#include <cstdint>
#include <initializer_list>
#include <vector>

#include "mikrobi/hal/types.hpp"

namespace harness {

// Single owner. Each operation drains before the next, including late completions.
// A fresh boot resets volatile ports, counter history and monotonic time only.
// Block operands are 32-bit sample offsets, less than half a cycle apart. Each
// completed block spans eight frames. Write operands are delays in microseconds,
// deadline 100 inclusive. Peer loss is before or after the write, chosen by seed.
// A torn page restarts the device immediately. Inspect flash only after reopening.
enum class Op { advance, block, write, peer_loss, reset, program, interrupt, inspect };
struct Step {
    Op op{};
    unsigned value = 0;
};
struct Observations {
    std::vector<mikrobi::hal::Status> completions;
    std::vector<unsigned> peer_values;
    std::vector<unsigned> programmed;
    std::vector<std::uint64_t> positions;
    unsigned wraps = 0, missed = 0, resets = 0;
    std::uint64_t now_us = 0;
};
Observations run_script(unsigned seed, std::initializer_list<Step> steps);
} // namespace harness
#endif
