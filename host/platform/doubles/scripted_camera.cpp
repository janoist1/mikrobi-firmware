#include "scripted_camera.hpp"

#include <cstring>

namespace mikrobi::host {

using hal::Status;

std::uint16_t ScriptedCamera::pixel(std::uint32_t seed, std::uint32_t frame, std::uint16_t x,
                                    std::uint16_t y) noexcept {
    // Odd multipliers make each input change the high bits that survive the shift.
    const auto mixed =
        (seed + frame * 0x9e37'79b9U + x * 0x85eb'ca6bU + y * 0xc2b2'ae35U) * 0x27d4'eb2fU;
    return static_cast<std::uint16_t>(mixed >> 16);
}

Status ScriptedCamera::capture(hal::Request request, hal::Buffer output,
                               hal::Receiver<hal::CameraFrame> receiver) noexcept {
    const auto now = clock_.now();
    if (const auto admitted = admission_.check(request, now); admitted != Status::ok) {
        return admitted;
    }
    if (frame_bytes() == 0) {
        return Status::unsupported;
    }
    if (output.bytes < frame_bytes()) {
        return Status::no_space;
    }
    if (denials_ > 0) {
        --denials_;
        return Status::busy;
    }
    const auto status = captures_.submit(request, receiver, output, {}, now);
    if (status == Status::ok) {
        captures_.newest().work = scripted_work(script.next(), now);
    }
    return status;
}

void ScriptedCamera::poll() noexcept {
    answer_ready<hal::CameraFrame>(
        captures_, clock_, [this](const auto &entry, hal::CameraFrame &event) noexcept {
            event.captured_at = clock_.now();
            render(captures_.data(entry));
            event.transfer.bytes = static_cast<std::uint32_t>(frame_bytes());
            event.width = geometry_.width;
            event.height = geometry_.height;
            event.stride_bytes = stride_bytes();
            return Status::ok;
        });
    captures_.visit_outcomes(
        [this](const auto &, Status status) noexcept { frame_ += status == Status::ok ? 1 : 0; });
    captures_.dispatch();
}

void ScriptedCamera::render(std::uint8_t *output) const noexcept {
    for (std::uint16_t y = 0; y < geometry_.height; ++y) {
        for (std::uint16_t x = 0; x < geometry_.width; ++x) {
            const auto value = pixel(seed_, frame_, x, y);
            std::memcpy(output, &value, sizeof(value));
            output += sizeof(value);
        }
    }
}

void ScriptedCamera::cancel(hal::Generation through) noexcept {
    admission_.retire(through);
    captures_.cancel(through, clock_.now());
}

} // namespace mikrobi::host
