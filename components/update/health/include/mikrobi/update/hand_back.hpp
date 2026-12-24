#ifndef MIKROBI_UPDATE_HAND_BACK_HPP
#define MIKROBI_UPDATE_HAND_BACK_HPP

#include <cstdint>
#include <optional>

#include "mikrobi/board/button.hpp"

namespace mikrobi::update {

// A person returns to the previous image with the one button of the robot. The screen offers it for
// a moment after the start, before the tasks of the robot exist. So nothing else reads the button
// meanwhile, and it is up again before anything else happens: before the robot starts, because a
// hold turns the volume and a tap talks, and before the chip restarts, because it starts its
// download mode with the button down.
class HandBack {
  public:
    static constexpr std::uint64_t offer_us = 2'000'000;
    static constexpr std::uint64_t hold_us = 10'000'000;

    enum class Step : std::uint8_t {
        offered,   // Say how.
        holding,   // Show `held`.
        let_go,    // Long enough. Say so.
        confirmed, // Reject the running image and restart.
        over,      // Start the robot.
    };

    // Once the offer is on the screen. `possible` is SlotView::can_return.
    HandBack(bool possible, hal::MonotonicTime shown) noexcept
        : step_(possible ? Step::offered : Step::over), since_(shown) {}

    // Regularly, with what the debouncer of the board says, until `confirmed` or `over`. A button
    // that was down before the app could look does not count.
    Step poll(const std::optional<board::Edge> &edge, hal::MonotonicTime now) noexcept;
    // In percent.
    unsigned held(hal::MonotonicTime now) const noexcept;

  private:
    Step step_;
    hal::MonotonicTime since_;
    bool down_ = false;
};

} // namespace mikrobi::update

#endif
