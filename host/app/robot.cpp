#include "robot.hpp"

#include <algorithm>
#include <utility>

namespace mikrobi::app {
using session::Phase;

namespace {
constexpr std::uint64_t audio_tick_us = audio::tick_us;
} // namespace

Robot::Robot(const Parts &parts, Config config, Link::Random random)
    : clock_(parts.clock), observer_(parts.observer), face_(parts.face), track_(parts.track),
      config_(std::move(config)), media_(parts.clock, parts.input, parts.output,
                                         hal::SampleDuration{std::uint64_t{16} * config_.tail_ms}),
      link_({parts.network, parts.clock, media_, parts.observer, parts.tx, parts.rx, nullptr,
             &tools_},
            config_.link, std::move(random)),
      random_(config_.seed) {
    device_.now.battery = config_.battery;
    device_.hearing.offer(tools::Knob::speech_gain, 100);
    device_.hearing.offer(tools::Knob::hold, static_cast<std::uint16_t>(config_.tail_ms));
    constexpr ui::Style style{};
    device_.hearing.offer(tools::Knob::eyes, number(style.eyes));
    device_.hearing.offer(tools::Knob::mouth, number(style.mouth));
    device_.hearing.offer(tools::Knob::colors, number(style.colors));
}

std::uint64_t Robot::next_due() const noexcept {
    return std::min(link_.next_due(), next_audio_us_);
}

// As the audio task and the front of the board.
void Robot::tune() noexcept {
    using tools::Knob;
    auto &tuning = device_.hearing;
    dress(face_, tuning);
    const auto phase = link_.state().phase;
    device_.talks = link_.online() && phase != Phase::idle && phase != Phase::waiting;
    const auto gain = tuning.wanted(Knob::speech_gain);
    const auto hold = tuning.wanted(Knob::hold);
    if (!device_.talks && !(tuning.settled(Knob::speech_gain) && tuning.settled(Knob::hold)) &&
        media_.tune(static_cast<std::uint16_t>(gain * 256U / 100U), {hold * 16U})) {
        tuning.took(Knob::speech_gain, gain);
        tuning.took(Knob::hold, hold);
    }
}

bool Robot::poll() noexcept {
    tune();
    link_.poll();
    const auto now = clock_.now().us;
    next_audio_us_ = now - now % audio_tick_us + audio_tick_us;
    if (outcome_ == Outcome::running) {
        if (link_.denied()) {
            quit(Outcome::denied);
        } else if (config_.run_ms && now >= config_.run_ms * 1000) {
            quit(Outcome::timed_out);
        } else {
            run();
        }
    }
    show();
    if (outcome_ != Outcome::running && link_.closed()) {
        media_.close();
        const bool dark = face_.close();
        return !media_.closed() || !dark;
    }
    return true;
}

void Robot::quit(Outcome why) noexcept {
    if (outcome_ == Outcome::running) {
        outcome_ = why;
        link_.stop();
    }
}

void Robot::show() noexcept {
    const auto next = mood_.read(link_, clock_.now().us);
    if (next != expression_ || !shown_) {
        shown_ = true;
        expression_ = next;
        observer_.note({clock_.now().us, name(next)});
        // Captions come with timed cues, whose capability the robot does not offer yet.
        face_.show(next, {});
    }
    face_.sound(media_.loudness());
    face_.poll();
}

bool Robot::holds(Step::For condition) const noexcept {
    const auto &state = link_.state();
    switch (condition) {
    case Step::For::online:
        return state.online;
    case Step::For::offline:
        return !state.online;
    case Step::For::listening:
        return state.phase == Phase::capture;
    case Step::For::thinking:
        return state.phase == Phase::thinking;
    case Step::For::playing:
        // Also a reply that was over before anybody looked.
        return state.phase == Phase::playing || link_.counts().sounded != replies_seen_;
    case Step::For::idle:
        return state.online && state.phase == Phase::idle;
    case Step::For::said:
        return !track_ || !track_->speaking();
    }
    return false;
}

// True once the wait or sleep is over.
bool Robot::wait(const Step &step) noexcept {
    const auto now = clock_.now().us;
    const bool sleep = step.action == Step::Do::sleep;
    if (!step_end_us_) {
        const auto jitter = step.jitter_ms ? random_() % (step.jitter_ms + 1) : 0;
        step_end_us_ = now + (step.ms + jitter) * 1000;
    }
    if (!sleep && holds(step.condition)) {
        if (step.condition == Step::For::playing || step.condition == Step::For::idle) {
            replies_seen_ = link_.counts().sounded;
        }
        return true;
    }
    if (now < *step_end_us_) {
        return false;
    }
    if (!sleep) {
        quit(Outcome::timed_out);
    }
    return sleep;
}

// False if the step had no effect.
bool Robot::press(const Step &step) noexcept {
    switch (step.action) {
    case Step::Do::talk:
        replies_seen_ = link_.counts().sounded;
        return link_.talk();
    case Step::Do::wake:
    case Step::Do::greet:
        replies_seen_ = link_.counts().sounded;
        return link_.wake(session::Detector::button, step.action == Step::Do::greet);
    case Step::Do::finish:
        return link_.finish();
    case Step::Do::cancel:
        return link_.cancel();
    case Step::Do::drop:
        return link_.drop();
    case Step::Do::quit:
        quit();
        return true;
    default:
        return true;
    }
}

// True once the step is over.
bool Robot::act(const Step &step) noexcept {
    if (step.action == Step::Do::wait || step.action == Step::Do::sleep) {
        return wait(step);
    }
    if (!press(step)) {
        ++ignored_;
        observer_.note({clock_.now().us, "step_ignored", 0, 0, std::int64_t(step_) + 1});
    }
    if (step.clip && track_) {
        track_->say(step.clip);
    }
    return true;
}

void Robot::run() noexcept {
    while (outcome_ == Outcome::running && step_ < config_.steps.size() &&
           act(config_.steps[step_])) {
        step_end_us_.reset();
        ++step_;
        if (step_ == config_.steps.size()) {
            quit();
        }
    }
}

} // namespace mikrobi::app
