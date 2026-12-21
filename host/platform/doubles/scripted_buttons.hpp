#ifndef MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_BUTTONS_HPP
#define MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_BUTTONS_HPP

#include <deque>

#include "../operation_queue.hpp"
#include "fixed_queue.hpp"
#include "mikrobi/hal/buttons.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "outcome_script.hpp"

namespace mikrobi::host {

// Button edges on a timeline. The first read of a generation starts listening. Edges before that
// are lost, edges between later reads are buffered. A new generation, also after a cancel, drops
// what the older generation left unread, as the FW-060 keyboard does. More than edge_capacity
// unread edges is an overrun: the next read fails with io_error and the buffer restarts empty.
class ScriptedButtons final : public hal::Buttons {
  public:
    static constexpr std::size_t edge_capacity = 8;

    explicit ScriptedButtons(const hal::MonotonicClock &clock)
        : clock_(clock), reads_(admission_, nullptr, 1) {}

    // Edges may be scheduled in any order. Simultaneous ones keep the order of the calls.
    void schedule(hal::Button button, hal::ButtonEdge edge, hal::MonotonicTime at);
    OutcomeScript script;

    hal::Status next(hal::Request request,
                     hal::Receiver<hal::ButtonEvent> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    struct Edge {
        hal::Button button{};
        hal::ButtonEdge edge{};
        hal::MonotonicTime at{};
    };
    void collect(hal::MonotonicTime now) noexcept;
    void listen(std::uint64_t generation) noexcept;

    const hal::MonotonicClock &clock_;
    Admission admission_;
    OperationQueue<hal::ButtonEvent, ScriptedWork> reads_;
    std::deque<Edge> timeline_;
    FixedQueue<Edge, edge_capacity> buffered_;
    std::uint64_t listening_ = 0; // Generation, zero before the first read.
    bool overrun_ = false;
};

} // namespace mikrobi::host

#endif
