#include "mikrobi/tls/time_keeper.hpp"

#include <algorithm>

namespace mikrobi::tls {

using hal::Status;

void TimeKeeper::poll(std::uint32_t online) noexcept {
    hal::WallTime now{};
    if (online != online_) {
        online_ = online;
        ready_ = 0;
        // The source may have lengthened its own waits while there was no network.
        if (due_ == UINT64_MAX && utc_.read(now) != Status::ok) {
            due_ = monotonic_.now().us;
        }
    }
    take_answer();
    if (online_ != 0 && monotonic_.now().us >= due_) {
        ask();
    }
    if (online_ == 0 || utc_.read(now) != Status::ok) {
        ready_ = 0;
    } else if (ready_ == 0) {
        last_ready_ += last_ready_ == UINT32_MAX ? 2 : 1; // Zero means not ready.
        ready_ = last_ready_;
    }
}

void TimeKeeper::doubt() noexcept {
    if (due_ == UINT64_MAX) {
        due_ = monotonic_.now().us;
    }
}

void TimeKeeper::take_answer() noexcept {
    hal::WallTime answer{};
    if (!source_.answer(answer)) {
        return;
    }
    hal::WallTime before{};
    const bool known = utc_.read(before) == Status::ok;
    if (!utc_.set(answer)) {
        ask_later();
        return;
    }
    window_us_ = first_wait_us;
    due_ = UINT64_MAX;
    const auto step = answer.unix_us - before.unix_us;
    if (known && (step > correction_us || step < -correction_us)) {
        ready_ = 0; // A new number follows.
    }
}

void TimeKeeper::ask() noexcept {
    if (source_.ask()) {
        due_ = UINT64_MAX;
    } else {
        ask_later();
    }
}

void TimeKeeper::ask_later() noexcept {
    due_ = monotonic_.now().us + window_us_;
    window_us_ = std::min(window_us_ * 2, last_wait_us);
}

} // namespace mikrobi::tls
