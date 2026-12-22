#include "scripted_buttons.hpp"

#include <algorithm>

namespace mikrobi::host {

using hal::Status;

void ScriptedButtons::schedule(hal::Button button, hal::ButtonEdge edge, hal::MonotonicTime at) {
    const auto later =
        std::upper_bound(timeline_.begin(), timeline_.end(), at.us,
                         [](std::uint64_t time, const Edge &known) { return time < known.at.us; });
    timeline_.insert(later, {button, edge, at});
}

void ScriptedButtons::collect(hal::MonotonicTime now) noexcept {
    for (; !timeline_.empty() && timeline_.front().at.us <= now.us; timeline_.pop_front()) {
        if (listening_ == 0) {
            continue;
        }
        if (!buffered_.push(timeline_.front())) {
            overrun_ = true;
            buffered_.clear();
            static_cast<void>(buffered_.push(timeline_.front()));
        }
    }
}

// Unread input belongs to the generation that was listening. This covers a cancel too, because only
// a newer generation can follow it.
void ScriptedButtons::listen(std::uint64_t generation) noexcept {
    if (generation != listening_) {
        listening_ = generation;
        overrun_ = false;
        buffered_.clear();
    }
}

Status ScriptedButtons::next(hal::Request request,
                             hal::Receiver<hal::ButtonEvent> receiver) noexcept {
    const auto now = clock_.now();
    collect(now);
    const auto status = reads_.submit(request, receiver, {}, {}, now);
    if (status == Status::ok) {
        reads_.newest().work = scripted_work(script.next(), now);
        listen(request.operation.generation.value);
    }
    return status;
}

void ScriptedButtons::poll() noexcept {
    const auto now = clock_.now();
    collect(now);
    reads_.expire(now);
    auto *read = reads_.pending();
    if (read != nullptr && now.us >= read->work.ready_us) {
        if (read->work.status != Status::ok) {
            reads_.finish(*read, read->work.status, clock_.now());
        } else if (overrun_) {
            if (reads_.finish(*read, Status::io_error, clock_.now()) == Status::io_error) {
                overrun_ = false;
                buffered_.clear();
            }
        } else if (!buffered_.empty()) {
            const auto edge = buffered_.front();
            if (reads_.finish(*read, Status::ok, clock_.now(),
                              {{}, edge.at, edge.button, edge.edge}) == Status::ok) {
                buffered_.pop(); // A late read leaves the edge for the next one.
            }
        }
    }
    reads_.dispatch();
}

void ScriptedButtons::cancel(hal::Generation through) noexcept {
    admission_.retire(through);
    reads_.cancel(through, clock_.now());
}

} // namespace mikrobi::host
