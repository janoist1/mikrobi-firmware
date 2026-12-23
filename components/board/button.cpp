#include "mikrobi/board/button.hpp"

namespace mikrobi::board {

std::optional<Edge> Debouncer::sample(bool down, hal::MonotonicTime now) noexcept {
    if (!started_ || down != raw_) {
        held_ = started_ ? held_ : down;
        started_ = true;
        raw_ = down;
        since_ = now;
        return std::nullopt;
    }
    if (now.us - since_.us < stable_us_) {
        return std::nullopt;
    }
    const bool held = held_;
    held_ = false;
    if (raw_ == reported_) {
        return std::nullopt;
    }
    reported_ = raw_;
    return Edge{raw_ ? hal::ButtonEdge::pressed : hal::ButtonEdge::released, since_, held};
}

} // namespace mikrobi::board
