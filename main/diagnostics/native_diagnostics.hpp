#ifndef MIKROBI_NATIVE_DIAGNOSTICS_HPP
#define MIKROBI_NATIVE_DIAGNOSTICS_HPP

#include "mikrobi/diagnostics/recorder.hpp"

namespace mikrobi::diagnostics {

// Once, from the main task. The recorder lives as long as the program.
//
// The developer profile also starts a console on USB-Serial-JTAG with the commands of
// diag::Command. Its task has the lowest priority above idle. The release profile has neither the
// console nor storage for events, only the totals of the recorder.
diag::Recorder &start() noexcept;

} // namespace mikrobi::diagnostics

#endif
