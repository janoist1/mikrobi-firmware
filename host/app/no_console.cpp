#include "console.hpp"

namespace mikrobi::app {

std::unique_ptr<Console> make_console(const hal::MonotonicClock &) { return nullptr; }

} // namespace mikrobi::app
