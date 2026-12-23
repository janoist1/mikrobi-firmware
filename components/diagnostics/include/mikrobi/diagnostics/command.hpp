#ifndef MIKROBI_DIAGNOSTICS_COMMAND_HPP
#define MIKROBI_DIAGNOSTICS_COMMAND_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace mikrobi::diag {

enum class Command : std::uint8_t { unknown, turns, clear, totals, mem, window, cpu, stack };

// Collects one line of the developer console. A word is a command only as a whole line, and nothing
// that was typed is ever printed.
class CommandLine {
  public:
    // A command when this character ends a line that is not empty.
    std::optional<Command> push(char character) noexcept;

  private:
    std::array<char, 8> text_{};
    std::size_t size_{}; // One more than fits means that the line is too long.
};

} // namespace mikrobi::diag

#endif
