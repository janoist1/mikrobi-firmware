#include "mikrobi/link/link.hpp"

#include <algorithm>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::link {

bool Link::start() noexcept {
    if (networks_.size == 0) {
        return false;
    }
    wanted_ = true;
    if (state_ == State::off) {
        state_ = State::waiting;
        due_ = clock_.now().us;
    }
    return true;
}

void Link::stop() noexcept {
    wanted_ = false;
    if (state_ == State::joining || state_ == State::online) {
        leave(Loss::none);
    } else if (state_ == State::waiting) {
        ended();
    }
}

void Link::poll() noexcept {
    Event event;
    while (driver_.next(event)) {
        handle(event);
    }
    if (clock_.now().us < due_) {
        return;
    }
    if (state_ == State::waiting) {
        join();
    } else if (state_ == State::joining) {
        leave(Loss::no_address);
    } else if (state_ == State::leaving) {
        ended(); // The down event never came.
    }
}

void Link::handle(const Event &event) noexcept {
    const bool active = state_ == State::joining || state_ == State::online;
    if (event.attempt != attempt_ || (!active && state_ != State::leaving)) {
        return;
    }
    switch (event.kind) {
    case Event::Kind::address:
        if (state_ == State::joining) {
            state_ = State::online;
            connected_ = true;
            online_since_us_ = clock_.now().us;
            due_ = UINT64_MAX;
        }
        return;
    case Event::Kind::address_lost:
        if (state_ == State::online) {
            leave(Loss::no_address);
        }
        return;
    case Event::Kind::down:
        if (active) {
            loss_ = event.loss;
        }
        ended();
        return;
    case Event::Kind::overrun:
        if (active) {
            leave(Loss::driver);
        }
        return;
    }
}

void Link::join() noexcept {
    MIKROBI_REQUIRE(index_ < networks_.size);
    if (++attempt_ == 0) {
        attempt_ = 1; // Zero means offline.
    }
    connected_ = false;
    state_ = State::joining;
    due_ = clock_.now().us + join_limit_us;
    if (!driver_.connect(networks_.items[index_], attempt_)) {
        loss_ = Loss::driver;
        ended();
    }
}

void Link::leave(Loss loss) noexcept {
    loss_ = loss;
    state_ = State::leaving;
    due_ = clock_.now().us + leave_limit_us;
    driver_.disconnect();
}

void Link::ended() noexcept {
    const auto now = clock_.now().us;
    bool pause = connected_;
    if (connected_) {
        failed_ = 0;
        if (now - online_since_us_ >= stable_us) {
            window_us_ = first_wait_us;
        }
    } else if (state_ != State::waiting) {
        index_ = (index_ + 1) % networks_.size;
        pause = ++failed_ >= networks_.size;
    }
    connected_ = false;
    if (!wanted_) {
        state_ = State::off;
        due_ = UINT64_MAX;
        return;
    }
    state_ = State::waiting;
    due_ = now;
    if (pause) {
        failed_ = 0;
        due_ += wait();
    }
}

std::uint64_t Link::wait() noexcept {
    const auto half = window_us_ / 2;
    window_us_ = std::min(window_us_ * 2, last_wait_us);
    return half + driver_.entropy() % (half + 1);
}

} // namespace mikrobi::link
