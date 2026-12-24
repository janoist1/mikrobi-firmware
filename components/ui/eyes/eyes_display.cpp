#include "mikrobi/ui/eyes_display.hpp"

#include <algorithm>

namespace mikrobi::ui {
using hal::Status;

namespace {
constexpr Geometry fallback{96, 80};

bool usable(const EyesConfig &config) noexcept {
    return supported(config.size) && config.frame_us > 0 && config.strip_us > 0;
}
} // namespace

EyesDisplay::EyesDisplay(hal::Display &port, const hal::MonotonicClock &clock, StripPool &pool,
                         const EyesConfig &config) noexcept
    : port_(port), clock_(clock), pool_(pool), config_(config), supported_(usable(config)),
      eyes_(supported_ ? config.size : fallback, config.seed, config.style), latest_(config.after),
      due_(clock.now()), current_at_(due_) {
    invalidate();
}

std::size_t EyesDisplay::in_flight() const noexcept {
    return static_cast<std::size_t>(std::count_if(
        loans_.begin(), loans_.end(), [](hal::Operation op) { return op.generation.value != 0; }));
}

bool EyesDisplay::pending() const noexcept {
    return std::find(loans_.begin(), loans_.end(), current_) != loans_.end();
}

std::uint64_t EyesDisplay::redraw_age_us() const noexcept {
    return clock_.now().us - current_at_.us;
}

void EyesDisplay::check() const noexcept {
    MIKROBI_INVARIANT(!active() || current_.generation.value == latest_.value);
    MIKROBI_INVARIANT(!active() || area_ < dirty_.size() || pending());
    MIKROBI_INVARIANT(!paused_ || !active());
    MIKROBI_INVARIANT(feedback_.late + feedback_.refused + feedback_.superseded <=
                      feedback_.dropped);
}

Status EyesDisplay::show(const VisibleState &state) noexcept {
    if (!supported_) {
        return Status::invalid;
    }
    const auto now = clock_.now();
    if (eyes_.update(state, now)) {
        unseen_since_ = unseen_since_.value_or(now);
        next_since_ = next_since_.value_or(now);
        urgent_ = true;
        retried_ = false;
    }
    return Status::ok;
}

void EyesDisplay::dress(const Style &style) noexcept {
    if (!(style == eyes_.style())) {
        eyes_.dress(style);
        dressed_ = true;
    }
}

void EyesDisplay::poll() noexcept {
    expire();
    port_.poll();
    expire();
    if (active() && !pending() && urgent_ && !frame_urgent_) {
        // Give way to the new activity between strips. An urgent frame itself runs to its end,
        // so a caller that keeps switching still gets complete frames.
        ++feedback_.superseded;
        drop(Status::ok);
    }
    if (active()) {
        if (!pending()) {
            submit();
        }
    } else if (supported_ && !paused_) {
        tick();
    }
    check();
}

// Keep the fixed grid and sample the animation at the tick itself. Late polls then change
// neither the frame rate nor the picture.
void EyesDisplay::tick() noexcept {
    const auto now = clock_.now();
    if (!urgent_ && now.us < due_.us) {
        return;
    }
    const auto missed = now.us < due_.us ? 0 : (now.us - due_.us) / config_.frame_us;
    feedback_.skipped += missed;
    const auto at = urgent_ ? now : hal::MonotonicTime{due_.us + missed * config_.frame_us};
    due_.us = at.us + config_.frame_us;
    begin(at);
}

void EyesDisplay::begin(hal::MonotonicTime at) noexcept {
    MIKROBI_REQUIRE(!active() && !paused_);
    eyes_.draw(drawing_, at);
    if (dressed_) {
        dressed_ = false;
        invalidate();
    }
    dirty_ = stale_;
    if (empty(dirty_[0])) {
        for (std::size_t i = 0; i < region_count; ++i) {
            dirty_[i + 1] = unite(dirty_[i + 1], changed(shown_[i], drawing_[i]));
        }
    }
    frame_at_ = at;
    frame_since_ = unseen_since_;
    next_since_.reset();
    frame_urgent_ = urgent_;
    urgent_ = false;
    area_ = 0;
    row_ = 0;
    advance(0);
    if (area_ == dirty_.size()) {
        finish(clock_.now());
        return;
    }
    ++latest_.value;
    current_ = {latest_, 0};
    submit();
}

// Move past painted rows to the next row or the next area with anything in it.
void EyesDisplay::advance(int rows) noexcept {
    row_ += rows;
    while (area_ < dirty_.size() && row_ >= dirty_[area_].height) {
        ++area_;
        row_ = 0;
    }
}

void EyesDisplay::submit() noexcept {
    MIKROBI_REQUIRE(active() && !pending() && area_ < dirty_.size());
    const auto free = std::find(loans_.begin(), loans_.end(), hal::Operation{});
    if (free == loans_.end()) {
        drop(Status::busy, true);
        return;
    }
    const auto index = static_cast<std::uint16_t>(free - loans_.begin());
    auto &slot = pool_[index];
    auto area = dirty_[area_];
    area.y += row_;
    area.height = std::min(area.height - row_, static_cast<int>(slot.size()) / area.width);
    paint(drawing_, area, slot.data());

    const auto stride = 2U * static_cast<std::uint32_t>(area.width);
    expected_bytes_ = stride * static_cast<std::uint32_t>(area.height);
    const hal::DisplayStrip strip{
        {{config_.pool_id, index}, expected_bytes_}, static_cast<std::uint16_t>(area.x),
        static_cast<std::uint16_t>(area.y),          static_cast<std::uint16_t>(area.width),
        static_cast<std::uint16_t>(area.height),     stride};
    MIKROBI_INVARIANT(strip.valid_extent() && expected_bytes_ <= sizeof(slot));
    ++current_.sequence;
    deadline_ = {{clock_.now().us + config_.strip_us}};
    const auto status =
        port_.present({current_, deadline_}, strip,
                      {this, [](void *context, const hal::BufferCompletion &event) noexcept {
                           static_cast<EyesDisplay *>(context)->complete(event);
                       }});
    if (status != Status::ok) {
        drop(status, true);
        return;
    }
    *free = current_;
    advance(area.height);
}

void EyesDisplay::complete(const hal::BufferCompletion &event) noexcept {
    const auto index = event.buffer.slot;
    const auto op = event.result.operation;
    if (event.buffer.pool != config_.pool_id || index >= loans_.size() ||
        op.generation.value == 0 || !(loans_[index] == op)) {
        return;
    }
    loans_[index] = {};
    if (!(current_ == op)) {
        return; // A dropped frame only returns its slot.
    }
    const auto now = clock_.now();
    if (deadline_.expired(now) || event.result.status == Status::timed_out) {
        drop(Status::timed_out);
    } else if (event.result.status != Status::ok || event.bytes != expected_bytes_) {
        drop(Status::io_error);
    } else if (area_ == dirty_.size()) {
        ++feedback_.presented;
        feedback_.transfer_observed = now;
        current_ = {};
        finish(now);
    }
}

// The panel now shows the whole snapshot.
void EyesDisplay::finish(hal::MonotonicTime now) noexcept {
    shown_ = drawing_;
    stale_ = {};
    feedback_.redraw_age_us = now.us - current_at_.us;
    feedback_.max_redraw_age_us = std::max(feedback_.max_redraw_age_us, feedback_.redraw_age_us);
    current_at_ = frame_at_;
    unseen_since_ = next_since_;
    if (frame_since_) {
        feedback_.activity_age_us = now.us - frame_since_->us;
        feedback_.max_activity_age_us =
            std::max(feedback_.max_activity_age_us, feedback_.activity_age_us);
    }
}

void EyesDisplay::drop(Status reason, bool refused) noexcept {
    MIKROBI_REQUIRE(active());
    ++feedback_.dropped;
    if (reason == Status::timed_out) {
        ++feedback_.late;
    } else if (refused) {
        ++feedback_.refused;
    }
    // Some strips may be on the panel already. Repaint all of them with a later frame.
    stale_ = dirty_;
    current_ = {};
    if (frame_urgent_ && !urgent_ && !retried_) {
        // Try once more without waiting for the tick. A dead port then falls back to the grid.
        urgent_ = true;
        retried_ = true;
    }
}

void EyesDisplay::expire() noexcept {
    if (active() && pending() && deadline_.expired(clock_.now())) {
        port_.cancel(current_.generation);
        drop(Status::timed_out);
    }
}

void EyesDisplay::invalidate() noexcept {
    stale_ = {};
    stale_[0] = eyes_.layout().screen;
}

void EyesDisplay::pause() noexcept {
    paused_ = true;
    if (active()) {
        port_.cancel(current_.generation);
        const auto retried = retried_;
        drop(Status::cancelled);
        retried_ = retried; // A pause is no failure, so the early retry stays available.
    }
    check();
}

void EyesDisplay::resume() noexcept {
    if (paused_) {
        paused_ = false;
        // Draw at the next poll. The pause itself is no delay and skips no tick.
        due_ = current_at_ = clock_.now();
        if (unseen_since_) {
            unseen_since_ = current_at_;
        }
        invalidate();
    }
    check();
}

} // namespace mikrobi::ui
