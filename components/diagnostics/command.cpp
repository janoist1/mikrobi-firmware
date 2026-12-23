#include "mikrobi/diagnostics/command.hpp"

#include <algorithm>
#include <string_view>

namespace mikrobi::diag {

std::optional<Command> CommandLine::push(char character) noexcept {
    if (character != '\n' && character != '\r') {
        if (size_ < text_.size()) {
            text_[size_] = character;
        }
        size_ = std::min(size_ + 1, text_.size() + 1);
        return std::nullopt;
    }
    const auto size = size_;
    size_ = 0;
    if (size == 0) {
        return std::nullopt;
    }
    constexpr std::array<std::string_view, 8> names{"",    "turns",  "clear", "totals",
                                                    "mem", "window", "cpu",   "stack"};
    if (size <= text_.size()) {
        const auto *const found = std::find(names.data(), names.data() + names.size(),
                                            std::string_view{text_.data(), size});
        if (found != names.data() + names.size()) {
            return static_cast<Command>(found - names.data());
        }
    }
    return Command::unknown;
}

} // namespace mikrobi::diag
