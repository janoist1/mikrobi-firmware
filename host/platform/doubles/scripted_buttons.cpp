#include "scripted_buttons.hpp"

namespace mikrobi::host {

using hal::Status;

void ScriptedButtons::schedule(hal::Button button, hal::ButtonEdge edge, hal::MonotonicTime at) {
    MIKROBI_REQUIRE(timeline_.empty() || timeline_.back().at.us <= at.us);
    timeline_.push_back({button, edge, at});
}

void ScriptedButtons::collect(hal::MonotonicTime now) noexcept {
    for (; !timeline_.empty() && timeline_.front().at.us <= now.us; timeline_.pop_front()) {
        if (listening_ == 0) {
            continue;
        }
        if (buffered_.size() == edge_capacity) {
            overrun_ = true;
            buffered_.clear();
        }
        buffered_.push_back(timeline_.front());
    }
}

Status ScriptedButtons::next(hal::Request request,
                             hal::Receiver<hal::ButtonEvent> receiver) noexcept {
    const auto now = clock_.now();
    collect(now);
    const auto status = reads_.submit(request, receiver, {}, {}, now);
    if (status == Status::ok) {
        reads_.newest().work = scripted_work(script.next(), now);
        listening_ = request.operation.generation.value;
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
            reads_.finish(*read, read->work.status, now);
        } else if (overrun_) {
            overrun_ = false;
            buffered_.clear();
            reads_.finish(*read, Status::io_error, now);
        } else if (!buffered_.empty()) {
            const auto edge = buffered_.front();
            buffered_.pop_front();
            reads_.finish(*read, Status::ok, now, {{}, edge.at, edge.button, edge.edge});
        }
    }
    reads_.dispatch();
}

void ScriptedButtons::cancel(hal::Generation through) noexcept {
    const auto now = clock_.now();
    collect(now);
    admission_.retire(through);
    reads_.cancel(through, now);
    if (listening_ <= through.value) {
        listening_ = 0;
        overrun_ = false;
        buffered_.clear();
    }
}

} // namespace mikrobi::host
