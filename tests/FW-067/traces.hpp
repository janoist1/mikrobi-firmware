#ifndef MIKROBI_TESTS_FW067_TRACES_HPP
#define MIKROBI_TESTS_FW067_TRACES_HPP

#include <string>
#include <vector>

namespace mikrobi::test {

enum class Story { turn, abort, loss };

// What one robot decided and what its server saw, in order and without times.
struct Traces {
    std::vector<std::string> robot;
    std::vector<std::string> server;
};

// The same story on the sim, which has its own translation unit because the fakes of FW-011 and
// FW-062 share a name.
Traces told_by_sim(Story story);

} // namespace mikrobi::test

#endif
