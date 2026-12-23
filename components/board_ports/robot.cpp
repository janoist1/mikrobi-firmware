#include "mikrobi/ports/robot.hpp"

#include <utility>

namespace mikrobi::ports {
using hal::Status;

namespace {
constexpr std::uint64_t doubt_again_us = 300'000'000;
constexpr std::uint64_t stop_limit_us = 2'000'000;
} // namespace

Conversation::Conversation(const app::Link::Ports &ports, const app::Link::Config &config,
                           app::Link::Random random, Shared &shared)
    : clock_(ports.clock), shared_(shared), allowed_(!config.bearer.empty()),
      link_(ports, config, std::move(random)) {}

void Conversation::poll(std::uint32_t way) noexcept {
    link_.follow(allowed_ ? way : 0);
    const auto presses = shared_.presses.load(std::memory_order_relaxed);
    if (presses != presses_) {
        presses_ = presses; // Two presses in one pass are one.
        link_.talk();
    }
    link_.poll();
    const auto expression = mood_.read(link_, clock_.now().us);
    shared_.expression.store(allowed_ ? expression : app::Expression::error,
                             std::memory_order_relaxed);
}

bool Conversation::doubts_time() noexcept {
    const auto now = clock_.now().us;
    if (!link_.denied() || now < doubt_us_) {
        return false;
    }
    doubt_us_ = now + doubt_again_us;
    return true;
}

void Conversation::stop() noexcept {
    if (!stopping_) {
        stopping_ = true;
        stop_us_ = clock_.now().us;
        link_.stop();
    }
}

bool Conversation::stopped() const noexcept {
    return stopping_ && (link_.closed() || clock_.now().us - stop_us_ >= stop_limit_us);
}

// A transfer that stands still only comes back with a restart. That blocks for up to 0.8 s, but
// there is no sound to disturb.
void AudioPart::poll() noexcept {
    remote_.serve(voice_);
    const auto now = clock_.now().us;
    if (duplex_.poll() == Status::ok || now < restart_us_ || !sound_.idle() ||
        !sound_.capture_idle()) {
        return;
    }
    duplex_.stop();
    sound_.playback().poll(); // The driver starts only after all its results are taken.
    duplex_.start();
    restart_us_ = clock_.now().us + retry_us;
}

void FrontPart::pressed(const hal::ButtonEvent &event) noexcept {
    reading_ = false;
    if (event.result.status == Status::ok && event.edge == hal::ButtonEdge::pressed) {
        shared_.presses.fetch_add(1, std::memory_order_relaxed);
    }
}

void FrontPart::poll() noexcept {
    if (!reading_) {
        reading_ = button_.next({{{1}, ++reads_}, {{UINT64_MAX}}},
                                {this, [](void *self, const hal::ButtonEvent &event) noexcept {
                                     static_cast<FrontPart *>(self)->pressed(event);
                                 }}) == Status::ok;
    }
    button_.poll();
    const auto expression = shared_.expression.load(std::memory_order_relaxed);
    if (expression != shown_ || !started_) {
        started_ = true;
        shown_ = expression;
        face_.show(expression, {});
    }
    face_.poll();
}

bool FrontPart::close() noexcept {
    button_.cancel({1});
    button_.poll();
    const bool dark = face_.close();
    face_.poll();
    return dark && !reading_;
}

} // namespace mikrobi::ports
