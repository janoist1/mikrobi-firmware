#include "mikrobi/app/face.hpp"

#include <array>
#include <cstddef>

namespace mikrobi::app {

const char *name(Expression expression) noexcept {
    constexpr std::array<const char *, 8> names{"eyes_neutral",  "eyes_attention", "eyes_listening",
                                                "eyes_thinking", "eyes_buffering", "eyes_speaking",
                                                "eyes_sleeping", "eyes_error"};
    return names[static_cast<std::size_t>(expression)];
}

} // namespace mikrobi::app
