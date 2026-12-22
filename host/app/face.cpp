#include "face.hpp"

#include <array>
#include <cstddef>

namespace mikrobi::app {

const char *name(Expression expression) noexcept {
    constexpr std::array<const char *, 8> names{"neutral",   "attention", "listening", "thinking",
                                                "buffering", "speaking",  "sleeping",  "error"};
    return names[static_cast<std::size_t>(expression)];
}

} // namespace mikrobi::app
