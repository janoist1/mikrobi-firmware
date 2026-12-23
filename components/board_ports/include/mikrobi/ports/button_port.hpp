#ifndef MIKROBI_PORTS_BUTTON_PORT_HPP
#define MIKROBI_PORTS_BUTTON_PORT_HPP

#include <array>
#include <optional>

#include "mikrobi/board/bring_up.hpp"
#include "mikrobi/hal/buttons.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

namespace mikrobi::ports {

// The one button of the board. Every poll takes one sample, so poll it every 10 ms or so. Edges
// count from the first read on. A button that was already down at the boot was never pressed as far
// as anybody saw, so only its release is an edge.
class ButtonPort final : public hal::Buttons {
  public:
    ButtonPort(board::BringUp &board, const hal::MonotonicClock &clock) noexcept
        : board_(board), clock_(clock) {}

    hal::Status next(hal::Request request,
                     hal::Receiver<hal::ButtonEvent> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    struct Read {
        hal::Request request{};
        hal::Receiver<hal::ButtonEvent> receiver{};
        bool cancelled = false;
    };
    void observe() noexcept;

    board::BringUp &board_;
    const hal::MonotonicClock &clock_;
    std::optional<Read> read_;
    std::array<board::Edge, 4> edges_{}; // Between two reads.
    std::size_t size_ = 0;
    bool overrun_ = false;
    bool wanted_ = false; // A read was accepted and not cancelled since.
    hal::Operation latest_{};
    std::uint64_t retired_ = 0;
};

} // namespace mikrobi::ports

#endif
