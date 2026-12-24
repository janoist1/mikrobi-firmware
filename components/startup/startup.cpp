#include "mikrobi/startup/startup.hpp"

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::startup {

namespace {
constexpr std::uint32_t face_limit_us = 500'000; // It takes about 0.1 s.
constexpr std::uint32_t face_poll_us = 1000;
} // namespace

bool failed(Reset reason) noexcept {
    switch (reason) {
    case Reset::software: // Only Machine::restart does that.
    case Reset::panic:
    case Reset::interrupt_watchdog:
    case Reset::task_watchdog:
    case Reset::brownout:
    case Reset::cpu_lockup:
        return true;
    default:
        return false;
    }
}

State Startup::run(board::Painter first_picture) noexcept {
    MIKROBI_REQUIRE(state_ == State::fresh);
    state_ = start(first_picture);
    return state_;
}

State Startup::start(board::Painter first_picture) noexcept {
    const auto entry = clock_.now();
    // Before anything that could have been the reason. If the bootloader does not return to the old
    // release, this ends the loop of every crash that `failed` can tell.
    reset_ = machine_.reset_reason();
    if (failed(reset_) && !machine_.another_image_failed()) {
        outputs_off();
        return State::held;
    }
    if (stop_.load(std::memory_order_relaxed)) {
        outputs_off();
        return State::stopped;
    }
    board_ = bring_up_.start(first_picture, {strips_[0].data(), strips_[0].size()});
    recorder_ = &machine_.start_diagnostics();
    boot_ = recorder_->begin(diag::Origin::boot, {0});
    recorder_->mark(boot_, diag::Event::app_entry, entry);
    if (!board_.ok()) {
        outputs_off(); // BringUp did that, but not if the first output itself failed.
        finish(diag::Outcome::failed);
        return State::dark;
    }
    recorder_->mark(boot_, diag::Event::first_visible_flush, *bring_up_.markers().first_display);
    if (stop_.load(std::memory_order_relaxed)) {
        put_away();
        finish(diag::Outcome::cancelled);
        return State::stopped;
    }
    if (!machine_.start_robot()) {
        finish(diag::Outcome::failed);
        if (show_failure()) {
            return State::error_face;
        }
        put_away();
        return State::dark;
    }
    return State::running; // A stop that came meanwhile is the first thing that `poll` does.
}

bool Startup::poll() noexcept {
    if (state_ != State::running && state_ != State::error_face) {
        return false;
    }
    if (stop_.load(std::memory_order_relaxed)) {
        state_ = stop();
        return false;
    }
    if (state_ == State::running) {
        const auto vitals = machine_.vitals();
        if (vitals.ready && !ready_) { // However late. Waiting for the network is no failure.
            ready_ = true;
            recorder_->mark(boot_, diag::Event::hello_complete, *vitals.ready);
        }
        healthy_ = health_.poll(vitals, clock_.now());
        if (healthy_) {
            finish(diag::Outcome::ok);
        }
    }
    return true;
}

State Startup::stop() noexcept {
    healthy_ = false;
    if (state_ == State::running && !machine_.stop_robot()) {
        // A task hangs and may still use the bus, the panel and the radio, so nothing is closed.
        // The two outputs belong to no task. Only a restart surely ends the radio, and after it
        // the old release starts, or this image holds.
        outputs_off();
        finish(diag::Outcome::failed);
        machine_.restart();
        return State::restarting;
    }
    put_away();
    finish(diag::Outcome::cancelled);
    return State::stopped;
}

bool Startup::show_failure() noexcept {
    const hal::Deadline deadline{{clock_.now().us + face_limit_us}};
    face_.show(ui::Face::failure, {1}, deadline);
    while (!face_.drained()) { // The deadline ends it.
        driver_.wait_us(face_poll_us);
        face_.poll();
    }
    return face_.feedback().presented == 1;
}

// Nothing is left to try if one of them fails.
void Startup::outputs_off() noexcept {
    driver_.set_backlight(0);
    driver_.set_rail(false);
}

// After a successful bring-up, when nobody else has the board. The bus goes before the rail, or its
// pull-ups would feed the codec. The panel stays open, because its close can block for good.
void Startup::put_away() noexcept {
    driver_.set_backlight(0);
    driver_.close(board::Part::i2c);
    driver_.set_rail(false);
}

void Startup::finish(diag::Outcome outcome) noexcept {
    if (!finished_) {
        finished_ = true;
        recorder_->finish(boot_, outcome);
    }
}

} // namespace mikrobi::startup
