#include "mikrobi/ui/boot.hpp"
#include "mikrobi/ui/raster.hpp"

#include <algorithm>

namespace mikrobi::ui {
using hal::Status;

namespace {
constexpr std::uint16_t sky = 0x463f;
constexpr std::uint16_t amber = 0xfdc6;
constexpr std::uint16_t mint = 0x57f7;
constexpr std::uint16_t coral = 0xfa49;

void draw_mark(Strip strip, Face face, int cx, int mark, int unit) noexcept {
    switch (face) {
    case Face::booting:
        for (int i : {-2, 0, 2}) {
            strip.rounded({cx + i * unit - unit / 2, mark, unit, unit}, unit, sky);
        }
        break;
    case Face::offline:
        strip.rounded({cx - 3 * unit, mark, 6 * unit, unit}, unit, amber);
        break;
    case Face::wake_acknowledged:
        for (int i : {-2, 0, 2}) {
            const int height = i == 0 ? 4 * unit : 2 * unit;
            strip.rounded({cx + i * unit - unit / 2, mark - height / 2, unit, height}, unit, mint);
        }
        break;
    case Face::failure:
        strip.rectangle({cx - unit / 2, mark - 2 * unit, unit, 2 * unit}, coral);
        strip.rectangle({cx - unit / 2, mark + unit, unit, unit}, coral);
        break;
    }
}

} // namespace

// Center a square motif, with the bottom quarter reserved for the status mark.
void draw(Strip strip, Geometry size, Face face) noexcept {
    const int unit = std::min(size.width, size.height) / 16;
    MIKROBI_REQUIRE(unit > 0);
    const int cx = size.width / 2;
    const int cy = size.height / 2 - unit;
    const int mark = cy + 6 * unit;
    strip.rectangle({0, strip.y, strip.width, strip.rows}, 0);
    for (int side : {-1, 1}) {
        const int x = cx + side * 4 * unit;
        switch (face) {
        case Face::booting:
            strip.rounded({x - 2 * unit, cy - unit, 4 * unit, 2 * unit}, unit, sky);
            break;
        case Face::offline:
            strip.rounded({x - 2 * unit, cy, 4 * unit, unit}, unit, amber);
            break;
        case Face::wake_acknowledged:
            strip.rounded({x - 2 * unit, cy - 3 * unit, 4 * unit, 6 * unit}, 2 * unit, mint);
            strip.rounded({x - unit, cy - 2 * unit, unit, unit}, unit, 0xffff);
            break;
        case Face::failure:
            for (int i = -2; i <= 2; ++i) {
                strip.rectangle({x + i * unit, cy + i * unit, unit, unit}, coral);
                strip.rectangle({x + i * unit, cy - i * unit, unit, unit}, coral);
            }
            break;
        }
    }
    draw_mark(strip, face, cx, mark, unit);
}

std::size_t BootDisplay::in_flight() const noexcept {
    return static_cast<std::size_t>(std::count_if(
        loans_.begin(), loans_.end(), [](hal::Operation op) { return op.generation.value != 0; }));
}

bool BootDisplay::pending() const noexcept {
    return std::find(loans_.begin(), loans_.end(), current_) != loans_.end();
}

Status BootDisplay::drop(Status reason, bool refused) noexcept {
    MIKROBI_REQUIRE(reason != Status::ok);
    ++feedback_.dropped;
    if (reason == Status::timed_out) {
        ++feedback_.late;
    } else if (refused) {
        ++feedback_.refused;
    }
    return reason;
}

Status BootDisplay::show(Face face, hal::Generation frame, hal::Deadline deadline) noexcept {
    expire();
    if (frame.value <= latest_) {
        return drop(Status::stale, true);
    }
    latest_ = frame.value;
    if (size_.width < 16 || size_.height < 16 || size_.width > pool_.front().size()) {
        return drop(Status::invalid, true);
    }
    if (deadline.expired(clock_.now())) {
        return drop(Status::timed_out);
    }
    if (active() || in_flight() == pool_.size()) {
        return drop(Status::busy, true);
    }
    face_ = face;
    current_ = {frame, 0};
    deadline_ = deadline;
    next_y_ = 0;
    const auto status = submit();
    MIKROBI_ENSURE(active() == (status == Status::ok));
    check();
    return status;
}

Status BootDisplay::submit() noexcept {
    MIKROBI_REQUIRE(active() && !pending() && next_y_ < size_.height);
    const auto free = std::find(loans_.begin(), loans_.end(), hal::Operation{});
    MIKROBI_INVARIANT(free != loans_.end());
    if (free == loans_.end()) {
        current_ = {};
        return drop(Status::busy, true);
    }
    const auto index = static_cast<std::uint16_t>(free - loans_.begin());
    auto &slot = pool_[index];
    const auto rows = static_cast<std::uint16_t>(
        std::min<std::size_t>(size_.height - next_y_, slot.size() / size_.width));
    draw({slot.data(), size_.width, next_y_, rows}, size_, face_);
    const auto stride = 2U * size_.width;
    expected_bytes_ = rows * stride;
    const hal::DisplayStrip strip{
        {{pool_id_, index}, expected_bytes_}, 0, next_y_, size_.width, rows, stride};
    MIKROBI_INVARIANT(strip.valid_extent() && expected_bytes_ <= sizeof(slot));
    ++current_.sequence;
    const auto status =
        port_.present({current_, deadline_}, strip,
                      {this, [](void *context, const hal::BufferCompletion &event) noexcept {
                           static_cast<BootDisplay *>(context)->complete(event);
                       }});
    if (status != Status::ok) {
        current_ = {};
        return drop(status, true);
    }
    lend(*free);
    next_y_ += rows;
    return Status::ok;
}

void BootDisplay::complete(const hal::BufferCompletion &event) noexcept {
    const auto index = event.buffer.slot;
    const auto op = event.result.operation;
    if (event.buffer.pool != pool_id_ || index >= loans_.size() || op.generation.value == 0 ||
        !(loans_[index] == op)) {
        return;
    }
    loans_[index] = {};
    MIKROBI_ENSURE(!(loans_[index] == op));
    if (!(current_ == op)) {
        return;
    }

    const auto now = clock_.now();
    if (deadline_.expired(now) || event.result.status == Status::timed_out) {
        drop(Status::timed_out);
    } else if (event.result.status != Status::ok || event.bytes != expected_bytes_) {
        drop(Status::io_error);
    } else if (next_y_ < size_.height) {
        return;
    } else {
        ++feedback_.presented;
        feedback_.last_presented = op.generation;
        feedback_.transfer_observed = now;
    }
    current_ = {};
}

void BootDisplay::expire() noexcept {
    if (active() && deadline_.expired(clock_.now())) {
        port_.cancel(current_.generation);
        current_ = {};
        drop(Status::timed_out);
    }
}

void BootDisplay::cancel(hal::Generation through) noexcept {
    latest_ = std::max(latest_, through.value);
    port_.cancel(through);
    if (active() && current_.generation.value <= through.value) {
        current_ = {};
        drop(deadline_.expired(clock_.now()) ? Status::timed_out : Status::cancelled);
    }
    MIKROBI_ENSURE(!active() || current_.generation.value > through.value);
    check();
}

void BootDisplay::poll() noexcept {
    expire();
    port_.poll();
    expire();
    if (active() && !pending()) {
        submit();
    }
    check();
}

} // namespace mikrobi::ui
