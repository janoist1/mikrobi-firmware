#ifndef MIKROBI_MAIN_T25S_ROBOT_HPP
#define MIKROBI_MAIN_T25S_ROBOT_HPP

#include "mikrobi/board/bring_up.hpp"
#include "mikrobi/diagnostics/recorder.hpp"
#include "mikrobi/ui/boot.hpp"

namespace mikrobi::t25s {

// A board after a successful bring-up. The robot takes it over. Everything lives as long as the
// program, and the strips are in internal DMA memory.
struct Board {
    board::Driver &driver;
    board::BringUp &bring_up;
    board::Panel &panel;
    ui::StripPool &strips;
};

// Starts the three tasks of the robot: session, audio and front. Once per boot, because the radio
// starts once. Returns before anything works. False: not enough memory, and nothing runs.
bool start(const Board &board, diag::Recorder &recorder) noexcept;

// Goodbye, silence, dark eyes, in this order. Blocks for up to 11 s, if every part hangs. False:
// a part did not end in time. Its memory stays valid, so a restart of the chip is safe either way.
bool stop() noexcept;

} // namespace mikrobi::t25s

#endif
