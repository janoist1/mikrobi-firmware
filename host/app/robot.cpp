#include "robot.hpp"

#include <algorithm>
#include <utility>

namespace mikrobi::app {
using session::Phase;

namespace {
constexpr std::uint64_t audio_tick_us = audio::tick_us;
constexpr std::uint64_t lost_shown_us = 1'000'000;

Expression expression_of(const session::State &state, bool denied) noexcept {
    if (!state.online) {
        return denied ? Expression::error : Expression::sleeping;
    }
    switch (state.phase) {
    case Phase::queued:
    case Phase::reserved:
        return Expression::attention;
    case Phase::capture:
        return Expression::listening;
    case Phase::thinking:
    case Phase::reply:
        return Expression::thinking;
    case Phase::buffering:
        return Expression::buffering;
    case Phase::playing:
    case Phase::draining:
        return Expression::speaking;
    default:
        return Expression::neutral;
    }
}
} // namespace

Robot::Robot(const Parts &parts, Config config, Link::Random random)
    : clock_(parts.clock), observer_(parts.observer), face_(parts.face), track_(parts.track),
      config_(std::move(config)), media_(parts.clock, parts.input, parts.output,
                                         hal::SampleDuration{std::uint64_t{16} * config_.tail_ms}),
      link_({parts.network, parts.clock, media_, parts.observer, parts.tx, parts.rx}, config_.link,
            std::move(random)),
      random_(config_.seed) {}

std::uint64_t Robot::next_due() const noexcept {
    return std::min(link_.next_due(), next_audio_us_);
}

bool Robot::poll() noexcept {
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

// Nobody hears about lost speech from the server, so the eyes show it until something new starts.
bool Robot::lost_speech() noexcept {
    const auto now = clock_.now().us;
    if (link_.counts().speech_lost != lost_seen_) {
        lost_seen_ = link_.counts().speech_lost;
        lost_until_us_ = now + lost_shown_us;
    }
    const auto phase = link_.state().phase;
    return now < lost_until_us_ && (phase == Phase::idle || phase == Phase::waiting);
}

void Robot::show() noexcept {
    const auto next =
        lost_speech() ? Expression::error : expression_of(link_.state(), link_.denied());
    if (next != expression_ || !shown_) {
        shown_ = true;
        expression_ = next;
        observer_.note({clock_.now().us, name(next)});
        // Captions come with timed cues, whose capability the robot does not offer yet.
        face_.show(next, {});
    }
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
        return state.phase == Phase::playing;
    case Step::For::idle:
        return state.online && state.phase == Phase::idle;
    case Step::For::said:
        return !track_ || !track_->speaking();
    }
    return false;
}

// True once the step is over.
bool Robot::act(const Step &step) noexcept {
    const auto now = clock_.now().us;
    switch (step.action) {
    case Step::Do::wait:
    case Step::Do::sleep: {
        const bool sleep = step.action == Step::Do::sleep;
        if (!step_end_us_) {
            const auto jitter = step.jitter_ms ? random_() % (step.jitter_ms + 1) : 0;
            step_end_us_ = now + (step.ms + jitter) * 1000;
        }
        if (!sleep && holds(step.condition)) {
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
    case Step::Do::talk:
        link_.talk();
        break;
    case Step::Do::wake:
    case Step::Do::greet:
        link_.wake(session::Detector::button, step.action == Step::Do::greet);
        break;
    case Step::Do::finish:
        link_.finish();
        break;
    case Step::Do::cancel:
        link_.cancel();
        break;
    case Step::Do::drop:
        link_.drop();
        break;
    case Step::Do::quit:
        quit();
        break;
    case Step::Do::say:
        break;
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
