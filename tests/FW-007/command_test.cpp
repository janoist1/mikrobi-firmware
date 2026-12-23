#include <doctest.h>

#include <string_view>
#include <vector>

#include "mikrobi/diagnostics/command.hpp"

using mikrobi::diag::Command;
using mikrobi::diag::CommandLine;

namespace {

std::vector<Command> typed(std::string_view text) {
    CommandLine line;
    std::vector<Command> commands;
    for (const auto character : text) {
        if (const auto command = line.push(character)) {
            commands.push_back(*command);
        }
    }
    return commands;
}

} // namespace

TEST_CASE("commands are whole lines with any line end") {
    CHECK(typed("turns\nclear\rtotals\r\nmem\n\nwindow\ncpu\nstack\n") ==
          std::vector{Command::turns, Command::clear, Command::totals, Command::mem,
                      Command::window, Command::cpu, Command::stack});
    CHECK(typed("mem").empty());
}

TEST_CASE("a wrong or too long line is one unknown command and leaves the next one alone") {
    CHECK(typed("me\nmemo\n mem\nmem\n") ==
          std::vector{Command::unknown, Command::unknown, Command::unknown, Command::mem});
    CHECK(typed("windowed\nwindowmem\nwindowmemwindowmem\ncpu\n") ==
          std::vector{Command::unknown, Command::unknown, Command::unknown, Command::cpu});
}
