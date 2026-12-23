#ifndef MIKROBI_DIAGNOSTICS_REPORT_HPP
#define MIKROBI_DIAGNOSTICS_REPORT_HPP

#include <array>
#include <cstdint>
#include <string_view>

#include "mikrobi/diagnostics/journal.hpp"

namespace mikrobi::diag {

// Where the text goes, in pieces of at most 128 B. Each function below ends with a whole line.
struct Output {
    void *context = nullptr;
    void (*write)(void *, std::string_view) noexcept = nullptr;
};

struct Memory {
    std::uint32_t free{}, minimum{}, largest{};
};
struct Heap {
    Memory internal, dma, psram; // dma is internal RAM that DMA can use.
};
// One instant. Counters of the SDK in microseconds, which wrap at 2^32.
struct Cpu {
    std::uint64_t wall_us{};
    std::array<std::uint32_t, 2> idle_us{};
};
// Numbers only. A task has no name here.
struct Task {
    std::uint32_t number{}, priority{}, stack_headroom_bytes{};
};

// Every turn takes two lines. The first is the LATENCY line that tools/trace parses. It has whole
// milliseconds and the events of the old firmware. The second is JSON with every device event and
// counter of metrics-v1.0 in microseconds. Null is a mark that was not observed.
// An incomplete turn has no LATENCY line, so that the parser counts it as unpaired and gives no
// latency. Its JSON says "incomplete":true, and nobody may take a latency from it either.
// The last line has the losses of the diagnostics itself.
void report(const Output &output, const Journal &journal, std::uint32_t events_lost) noexcept;

// These two are lines that tools/trace parses.
void report(const Output &output, const Heap &heap) noexcept;
void report(const Output &output, const Cpu &cpu) noexcept;
// JSON counters. Here the minimum covers the window that the caller measured. The largest blocks
// are one sample at its end, not the smallest of the window.
void report_window(const Output &output, const Heap &heap) noexcept;
// One line for the tasks, then the smallest headroom as a JSON counter.
void report(const Output &output, const Task *tasks, std::size_t size) noexcept;
// The totals since the start as JSON counters. They wrap at 2^32.
void report(const Output &output, const Recorder &recorder) noexcept;

} // namespace mikrobi::diag

#endif
