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
    // A queued block is the history of the next one.
    auto expected = generation == generation_ ? history_end_ : std::nullopt;
    const auto *queued = blocks_.latest_pending();
    if (queued != nullptr && queued->request.operation.generation.value == generation) {
        expected = queued->work.through;
    }
    const auto continues = !expected || first.value == expected->value;
    Block block{};
    block.first = first;
    if (pcm.bytes % hal::pcm16_frame_bytes != 0 || !continues ||
        !hal::advance(first, {pcm.bytes / hal::pcm16_frame_bytes}, block.through)) {
        return Status::invalid;
    }
    const auto status = blocks_.submit(request, receiver, pcm, block, now);
    if (status == Status::ok) {
        static_cast<ScriptedWork &>(blocks_.newest().work) = scripted_work(script.next(), now);
        if (generation != generation_) {
            generation_ = generation;
            history_end_.reset();
        }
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
        if (entry.request.operation.generation.value != generation_) {
            return;
        }
        if (status == Status::ok) {
            history_end_ = entry.work.through;
        } else {
            history_end_.reset();
        }
    });
    blocks_.dispatch();
}

void ScriptedWake::cancel(hal::Generation through) noexcept {
    admission_.retire(through);
    blocks_.cancel(through, clock_.now());
    if (generation_ <= through.value) {
        history_end_.reset();
    }
}

} // namespace mikrobi::host
