#include "mikrobi/ports/button_port.hpp"

#include <algorithm>
#include <utility>

namespace mikrobi::ports {
using hal::Status;

Status ButtonPort::next(hal::Request request, hal::Receiver<hal::ButtonEvent> receiver) noexcept {
    const auto op = request.operation;
    const auto generation = op.generation.value;
    if (generation == 0 || op.sequence == 0 || !receiver.notify) {
        return Status::invalid;
    }
    if (generation <= retired_ || generation < latest_.generation.value) {
        return Status::stale;
    }
    if (generation == latest_.generation.value && op.sequence <= latest_.sequence) {
        return Status::invalid;
    }
    if (request.deadline.expired(clock_.now())) {
        return Status::timed_out;
    }
    if (read_) {
        return Status::busy;
    }
    latest_ = op;
    read_ = Read{request, receiver};
    wanted_ = true;
    return Status::ok;
}

void ButtonPort::observe() noexcept {
    const auto edge = board_.poll_button();
    if (!edge || !wanted_ || (edge->held_at_boot && edge->edge == hal::ButtonEdge::pressed)) {
        return;
    }
    if (size_ == edges_.size()) {
        overrun_ = true;
        return;
    }
    edges_[size_++] = *edge;
}

void ButtonPort::poll() noexcept {
    observe();
    if (!read_) {
        return;
    }
    hal::ButtonEvent event;
    event.result = {read_->request.operation, Status::ok};
    if (read_->cancelled) {
        event.result.status = Status::cancelled;
    } else if (read_->request.deadline.expired(clock_.now())) {
        event.result.status = Status::timed_out; // The edges stay for the next read.
    } else if (overrun_) {
        event.result.status = Status::io_error;
        overrun_ = false;
        size_ = 0;
    } else if (size_ != 0) {
        event.observed_at = edges_[0].at;
        event.edge = edges_[0].edge;
        std::move(edges_.begin() + 1, edges_.begin() + size_, edges_.begin());
        --size_;
    } else {
        return;
    }
    const auto receiver = read_->receiver;
    read_.reset();
    receiver.notify(receiver.context, event);
}

void ButtonPort::cancel(hal::Generation through) noexcept {
    retired_ = std::max(retired_, through.value);
    if (through.value >= latest_.generation.value) {
        wanted_ = overrun_ = false;
        size_ = 0;
        if (read_) {
            read_->cancelled = true;
        }
    }
}

} // namespace mikrobi::ports
