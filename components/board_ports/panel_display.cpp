#include "mikrobi/ports/panel_display.hpp"

#include <algorithm>
#include <utility>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::ports {
using hal::Status;

bool PanelDisplay::lent(std::uint16_t slot) const noexcept {
    return std::any_of(jobs_.begin(), jobs_.begin() + size_,
                       [slot](const Job &job) { return job.strip.pixels.handle.slot == slot; });
}

Status PanelDisplay::present(hal::Request request, hal::DisplayStrip strip,
                             hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    const auto op = request.operation;
    const auto generation = op.generation.value;
    const auto pixels = strip.pixels;
    if (generation == 0 || op.sequence == 0 || !receiver.notify) {
        return Status::invalid;
    }
    if (generation <= retired_ || generation < latest_.generation.value) {
        return Status::stale;
    }
    const auto &shape = panel_.shape();
    if ((generation == latest_.generation.value && op.sequence <= latest_.sequence) ||
        pixels.handle.pool != pool_id || pixels.handle.slot >= pool_.size() ||
        lent(pixels.handle.slot) || pixels.bytes > sizeof(ui::StripSlot) || !strip.valid_extent() ||
        std::uint32_t{strip.x} + strip.width > shape.width() ||
        std::uint32_t{strip.y} + strip.height > shape.height()) {
        return Status::invalid;
    }
    if (request.deadline.expired(clock_.now())) {
        return Status::timed_out;
    }
    MIKROBI_INVARIANT(size_ < jobs_.size()); // Every waiting job has a slot of its own.
    latest_ = op;
    jobs_[size_++] = {request, strip, receiver, {}};
    start();
    return Status::ok;
}

void PanelDisplay::finish(std::size_t index, Status status) noexcept {
    auto &job = jobs_[index];
    MIKROBI_REQUIRE(index < size_ && !job.terminal);
    job.terminal = job.request.deadline.expired(clock_.now()) ? Status::timed_out : status;
}

// Hands the next strip to the panel, unless that is still busy with one.
void PanelDisplay::start() noexcept {
    for (std::size_t i = 0; i < size_ && !sending_; ++i) {
        if (jobs_[i].terminal) {
            continue;
        }
        const auto &strip = jobs_[i].strip;
        const auto status = panel_.begin(
            strip, reinterpret_cast<const std::byte *>(pool_[strip.pixels.handle.slot].data()));
        if (status == Status::busy) {
            return; // The driver still reads what is left of a cancelled strip.
        }
        if (status == Status::ok) {
            sending_ = true;
        } else {
            finish(i, status);
        }
    }
}

void PanelDisplay::dispatch() noexcept {
    while (size_ != 0 && jobs_[0].terminal) {
        const auto done = jobs_[0];
        std::move(jobs_.begin() + 1, jobs_.begin() + size_, jobs_.begin());
        jobs_[--size_] = {};
        const auto pixels = done.strip.pixels;
        done.receiver.notify(done.receiver.context,
                             {{done.request.operation, *done.terminal},
                              pixels.handle,
                              *done.terminal == Status::ok ? pixels.bytes : 0});
    }
}

void PanelDisplay::poll() noexcept {
    for (std::size_t i = 0; i < size_; ++i) {
        if (jobs_[i].terminal) {
            continue;
        }
        const bool active = std::exchange(sending_, false);
        const auto status = active ? panel_.poll() : Status::busy;
        if (status != Status::busy) {
            finish(i, status);
        } else if (jobs_[i].request.deadline.expired(clock_.now())) {
            if (active) {
                panel_.cancel();
            }
            finish(i, Status::timed_out);
        } else {
            sending_ = active;
            break;
        }
    }
    start();
    dispatch();
}

void PanelDisplay::cancel(hal::Generation through) noexcept {
    retired_ = std::max(retired_, through.value);
    for (std::size_t i = 0; i < size_; ++i) {
        if (jobs_[i].terminal || jobs_[i].request.operation.generation.value > through.value) {
            continue;
        }
        // Generations never go back, so the oldest job without a result is always among these.
        if (std::exchange(sending_, false)) {
            panel_.cancel();
        }
        finish(i, Status::cancelled);
    }
}

} // namespace mikrobi::ports
