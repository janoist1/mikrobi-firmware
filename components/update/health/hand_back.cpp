#include "mikrobi/update/hand_back.hpp"

#include <algorithm>

namespace mikrobi::update {

HandBack::Step HandBack::poll(const std::optional<board::Edge> &edge,
                              hal::MonotonicTime now) noexcept {
    if (edge) {
        down_ = edge->edge == hal::ButtonEdge::pressed && !edge->held_at_boot;
    }
    switch (step_) {
    case Step::offered:
        if (down_) {
            step_ = Step::holding;
            since_ = now;
        } else if (now.us - since_.us >= offer_us) {
            step_ = Step::over;
        }
        break;
    case Step::holding:
        if (!down_) {
            step_ = Step::over;
        } else if (now.us - since_.us >= hold_us) {
            step_ = Step::let_go;
        }
        break;
    case Step::let_go:
        if (!down_) {
            step_ = Step::confirmed;
        }
        break;
    case Step::confirmed:
    case Step::over:
        break;
    }
    return step_;
}

unsigned HandBack::held(hal::MonotonicTime now) const noexcept {
    if (step_ == Step::holding) {
        return static_cast<unsigned>(std::min(now.us - since_.us, hold_us) * 100 / hold_us);
    }
    return step_ == Step::let_go || step_ == Step::confirmed ? 100 : 0;
}

} // namespace mikrobi::update
