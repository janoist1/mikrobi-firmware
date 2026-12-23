#ifndef MIKROBI_PORTS_PANEL_DISPLAY_HPP
#define MIKROBI_PORTS_PANEL_DISPLAY_HPP

#include <array>
#include <optional>

#include "mikrobi/board/panel.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/ui/boot.hpp"

namespace mikrobi::ports {

// The panel as the display port of the HAL. The strips come from the two slots of the pool, so at
// most two wait. The panel transfers one at a time.
class PanelDisplay final : public hal::Display {
  public:
    static constexpr std::uint16_t pool_id = 1;
    PanelDisplay(board::Panel &panel, const hal::MonotonicClock &clock,
                 const ui::StripPool &pool) noexcept
        : panel_(panel), clock_(clock), pool_(pool) {}

    hal::Status present(hal::Request request, hal::DisplayStrip strip,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    struct Job {
        hal::Request request{};
        hal::DisplayStrip strip{};
        hal::Receiver<hal::BufferCompletion> receiver{};
        std::optional<hal::Status> terminal{};
    };

    bool lent(std::uint16_t slot) const noexcept;
    void finish(std::size_t index, hal::Status status) noexcept;
    void start() noexcept;
    void dispatch() noexcept;

    board::Panel &panel_;
    const hal::MonotonicClock &clock_;
    const ui::StripPool &pool_;
    std::array<Job, std::tuple_size_v<ui::StripPool>> jobs_{};
    std::size_t size_ = 0;
    bool sending_ = false; // The oldest job without a result has the panel.
    hal::Operation latest_{};
    std::uint64_t retired_ = 0;
};

} // namespace mikrobi::ports

#endif
