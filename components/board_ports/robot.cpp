#include "mikrobi/ports/robot.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

namespace mikrobi::ports {
using hal::Status;

namespace {
constexpr std::uint64_t doubt_again_us = 300'000'000;
constexpr std::uint64_t stop_limit_us = 2'000'000;
constexpr std::uint64_t audio_limit_us = 3'000'000; // A start of the audio takes 1.5 s at most.
constexpr std::uint32_t block = std::tuple_size_v<wake::Block>;
constexpr std::uint32_t still_ms = 200; // Of the audio task, which passes every 10 ms.

std::uint32_t milliseconds(std::uint64_t us) noexcept {
    return static_cast<std::uint32_t>(us / 1000);
}
} // namespace

Vitals vitals(const Shared &shared, const app::RemoteVoice &remote,
              hal::MonotonicTime now) noexcept {
    Vitals result;
    // Catches an audio task that hangs, which can report nothing itself. It may have
    // passed after the caller took the time, which gives a huge difference.
    const bool running = shared.sound.load(std::memory_order_acquire) == Shared::Sound::running;
    const auto still = milliseconds(now.us) - shared.well_ms.load(std::memory_order_relaxed);
    result.audio = running && (still <= still_ms || still > UINT32_MAX / 2);
    result.faults = shared.faults.load(std::memory_order_relaxed) + remote.timeouts();
    if (shared.online.load(std::memory_order_acquire)) {
        result.ready = hal::MonotonicTime{shared.online_us};
    }
    return result;
}

bool radio_may_start(const Shared &shared, hal::MonotonicTime since,
                     hal::MonotonicTime now) noexcept {
    return shared.sound.load(std::memory_order_acquire) != Shared::Sound::off ||
           now.us - since.us >= audio_limit_us;
}

Conversation::Conversation(const app::Link::Ports &ports, const app::Link::Config &config,
                           app::Link::Random random, Shared &shared)
    : clock_(ports.clock), voice_(ports.voice), observer_(ports.observer), shared_(shared),
      allowed_(!config.bearer.empty()), link_(ports, config, std::move(random)) {}

void Conversation::watch_sound(Shared::Sound sound) noexcept {
    if (sound == Shared::Sound::off || broken_ == (sound == Shared::Sound::failed)) {
        return;
    }
    broken_ = !broken_;
    const auto step = shared_.fault.load(std::memory_order_relaxed);
    observer_.note({clock_.now().us, broken_ ? "audio_failed" : "audio_back", 0, 0,
                    broken_ ? static_cast<int>(step) : 0});
}

// The session trails the capture clock by a pass, so the wake may be a little ahead of it.
void Conversation::take_wake(std::uint32_t wake) noexcept {
    constexpr std::uint32_t blocks = UINT32_MAX / 2; // Where the number of a block wraps.
    const auto heard = voice_.heard();
    const auto passed = (static_cast<std::uint32_t>(heard / block) - wake / 2) & blocks;
    const auto back = reach + (passed > blocks / 2 ? 0 : std::uint64_t{passed} * block);
    link_.detected(wake % 2 == 0 ? session::Detector::model_a : session::Detector::model_b,
                   heard - std::min(heard, back));
}

void Conversation::poll(std::uint32_t way) noexcept {
    link_.follow(allowed_ ? way : 0);
    const auto sound = shared_.sound.load(std::memory_order_acquire);
    watch_sound(sound);
    const auto presses = shared_.presses.load(std::memory_order_relaxed);
    if (presses != presses_) {
        presses_ = presses; // Two presses in one pass are one.
        if (sound == Shared::Sound::running) {
            link_.talk();
        }
    }
    // What the session cannot take now is forgotten, because a late start surprises.
    const auto wake = shared_.wake.exchange(0, std::memory_order_relaxed);
    if (wake != 0 && sound == Shared::Sound::running) {
        take_wake(wake);
    }
    if (sound != Shared::Sound::running) {
        link_.fail(); // Also a turn that the server asked for.
    }
    link_.poll();
    if (link_.online() && !shared_.online.load(std::memory_order_relaxed)) {
        shared_.online_us = clock_.now().us;
        shared_.online.store(true, std::memory_order_release);
    }
    const auto expression = mood_.read(link_, clock_.now().us);
    shared_.expression.store(allowed_ && !broken_ ? expression : app::Expression::error,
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

audio::driver::Outcome AudioPart::start() noexcept {
    const auto outcome = duplex_.start();
    if (!outcome.ok()) {
        shared_.fault.store(outcome.step, std::memory_order_relaxed);
        shared_.faults.fetch_add(1, std::memory_order_relaxed);
    }
    // Before `running`, which `vitals` reads with it.
    shared_.well_ms.store(milliseconds(clock_.now().us), std::memory_order_relaxed);
    shared_.sound.store(outcome.ok() ? Shared::Sound::running : Shared::Sound::failed,
                        std::memory_order_release);
    restart_us_ = clock_.now().us + retry_us;
    return outcome;
}

// A transfer that stands still only comes back with a restart. That blocks for up to 1.7 s, but
// there is no sound to disturb.
void AudioPart::poll() noexcept {
    remote_.serve(voice_);
    const auto health = duplex_.poll();
    if (health == Status::ok) {
        shared_.well_ms.store(milliseconds(clock_.now().us), std::memory_order_relaxed);
        return;
    }
    if (health == Status::io_error &&
        shared_.sound.load(std::memory_order_relaxed) == Shared::Sound::running) {
        shared_.faults.fetch_add(1, std::memory_order_relaxed);
        shared_.fault.store(audio::driver::Step::done, std::memory_order_relaxed);
        shared_.sound.store(Shared::Sound::failed, std::memory_order_release);
    }
    if (clock_.now().us < restart_us_ || !sound_.idle() || !sound_.capture_idle()) {
        return;
    }
    duplex_.stop();
    sound_.playback().poll(); // The driver starts only after all its results are taken.
    start();
}

std::optional<wake::Hit> WakePart::poll() noexcept {
    std::optional<wake::Hit> hit;
    for (const wake::Queue::Heard *heard = nullptr; !hit && (heard = ears_.front()) != nullptr;) {
        hit = detector_.hear(heard->first, heard->pcm);
        ears_.pop();
    }
    if (hit) {
        shared_.wake.store(static_cast<std::uint32_t>(hit->end / block) * 2 + hit->model,
                           std::memory_order_relaxed);
    }
    return hit;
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
