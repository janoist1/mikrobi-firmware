#include "scripted_wake.hpp"

namespace mikrobi::host {

using hal::Status;

Status ScriptedWake::infer(hal::Request request, hal::Buffer pcm, hal::SamplePosition first,
                           hal::SampleRate rate, hal::Receiver<hal::WakeResult> receiver) noexcept {
    if (rate.hz != rate_hz) {
        return Status::unsupported;
    }
    const auto now = clock_.now();
    if (const auto admitted = admission_.check(request, now); admitted != Status::ok) {
        return admitted;
    }
    const auto generation = request.operation.generation.value;
    const auto continues = generation != newest_.generation.value || !history_end_ ||
                           first.value == history_end_->value;
    Block block{};
    block.first = first;
    if (pcm.bytes % hal::pcm16_frame_bytes != 0 || !continues ||
        !hal::advance(first, {pcm.bytes / hal::pcm16_frame_bytes}, block.through)) {
        return Status::invalid;
    }
    const auto status = blocks_.submit(request, receiver, pcm, block, now);
    if (status == Status::ok) {
        static_cast<ScriptedWork &>(blocks_.newest().work) = scripted_work(script.next(), now);
        newest_ = request.operation;
        history_end_ = block.through;
    }
    return status;
}

void ScriptedWake::poll() noexcept {
    answer_ready<hal::WakeResult>(blocks_, clock_,
                                  [this](const auto &entry, hal::WakeResult &event) noexcept {
                                      event.transfer.bytes = entry.buffer.bytes;
                                      event.through = entry.work.through;
                                      for (const auto &hit : hits_) {
                                          if (hit.position.value >= entry.work.first.value &&
                                              hit.position.value < entry.work.through.value) {
                                              event.detector = hit.detector;
                                          }
                                      }
                                      return Status::ok;
                                  });
    blocks_.visit_outcomes([this](const auto &entry, Status status) noexcept {
        const auto operation = entry.request.operation;
        if (status != Status::ok && operation.sequence == newest_.sequence &&
            operation.generation.value == newest_.generation.value) {
            history_end_.reset();
        }
    });
    blocks_.dispatch();
}

void ScriptedWake::cancel(hal::Generation through) noexcept {
    admission_.retire(through);
    blocks_.cancel(through, clock_.now());
}

} // namespace mikrobi::host
