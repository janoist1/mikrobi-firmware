#include "line.hpp"

#include <algorithm>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::app {
namespace {
bool cancels(Line::Kind kind) noexcept {
    return kind == Line::Kind::cancel || kind == Line::Kind::cancelled;
}
} // namespace

void Line::expect(Message message) noexcept {
    if (size_ == queue_.size()) {
        broken_ = true;
        return;
    }
    queue_[size_++] = message;
}

void Line::drop(std::size_t index) noexcept {
    MIKROBI_REQUIRE(index < size_);
    std::copy(queue_.begin() + static_cast<std::ptrdiff_t>(index) + 1,
              queue_.begin() + static_cast<std::ptrdiff_t>(size_),
              queue_.begin() + static_cast<std::ptrdiff_t>(index));
    --size_;
}

void Line::withdraw(std::uint32_t turn, bool upload_only) noexcept {
    std::size_t index = tracked_ && committed_ ? 1 : 0;
    while (index < size_) {
        const auto &item = queue_[index];
        const bool upload = item.kind == Kind::media || item.kind == Kind::upload;
        if (item.turn == turn && (upload_only ? upload : !cancels(item.kind))) {
            drop(index);
        } else {
            ++index;
        }
    }
}

std::optional<Line::Written> Line::take_written(std::uint64_t order) noexcept {
    if (done_ == 0 || written_[0].order >= order) {
        return std::nullopt;
    }
    const auto first = written_[0];
    written_[0] = written_[1];
    --done_;
    return first;
}

unsigned Line::count(bool packets) const noexcept {
    return static_cast<unsigned>(std::count_if(
        queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(size_),
        [packets](const Message &item) { return (item.kind == Kind::media) == packets; }));
}

void Line::reset() noexcept {
    size_ = done_ = 0;
    left_ = 0;
    tracked_ = committed_ = broken_ = false;
}

// The first submission of a frame carries all of it, so its size and opcode name the message.
void Line::begin(std::uint32_t bytes) noexcept {
    left_ = bytes;
    committed_ = tracked_ = false;
    const auto opcode = out_[0] & 0x8fU;
    if ((opcode != 0x81U && opcode != 0x82U) || size_ == 0) {
        return; // The upgrade request, the hello or a WebSocket control frame.
    }
    const auto &front = queue_[0];
    const std::size_t header = front.bytes < 126 ? 6 : 8;
    tracked_ = true;
    broken_ = broken_ || bytes != header + front.bytes ||
              (opcode == 0x82U) != (front.kind == Kind::media);
}

void Line::sent(const hal::BufferCompletion &event) noexcept {
    ++order_;
    if (event.result.operation.generation.value <= retired_ || left_ == 0 ||
        event.result.status != hal::Status::ok || event.bytes == 0 || event.bytes > left_) {
        return;
    }
    committed_ = true;
    left_ -= event.bytes;
    if (left_ != 0 || !tracked_) {
        return;
    }
    const auto front = queue_[0];
    drop(0);
    tracked_ = false;
    if (cancels(front.kind)) {
        // Both directions can have one outstanding control, never more.
        broken_ = broken_ || done_ == written_.size();
        if (done_ < written_.size()) {
            written_[done_++] = {front.kind, clock_.now().us, order_};
        }
    }
}

hal::Status Line::connect(hal::Request request, const hal::TlsEndpoint &endpoint,
                          hal::Receiver<hal::ConnectResult> receiver) noexcept {
    reset();
    return port_.connect(request, endpoint, receiver);
}

hal::Status Line::send(hal::Request request, hal::Buffer input,
                       hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    const bool first = left_ == 0;
    if (first) {
        begin(input.bytes);
    }
    sending_ = receiver;
    const auto status = port_.send(
        request, input, {this, [](void *self, const hal::BufferCompletion &event) noexcept {
                             auto &line = *static_cast<Line *>(self);
                             line.sent(event);
                             line.sending_.notify(line.sending_.context, event);
                         }});
    if (first && status != hal::Status::ok) {
        left_ = 0;
        tracked_ = false;
    }
    return status;
}

hal::Status Line::receive(hal::Request request, hal::Buffer output,
                          hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    receiving_ = receiver;
    return port_.receive(request, output,
                         {this, [](void *self, const hal::BufferCompletion &event) noexcept {
                              auto &line = *static_cast<Line *>(self);
                              line.heard_us_ = line.clock_.now().us;
                              line.heard_order_ = ++line.order_;
                              line.receiving_.notify(line.receiving_.context, event);
                          }});
}

hal::Status Line::abort(hal::Request request, hal::Generation through,
                        hal::Receiver<hal::Completion> receiver) noexcept {
    return port_.abort(request, through, receiver);
}

void Line::cancel(hal::Generation through) noexcept {
    retired_ = std::max(retired_, through.value);
    reset();
    port_.cancel(through);
}

} // namespace mikrobi::app
