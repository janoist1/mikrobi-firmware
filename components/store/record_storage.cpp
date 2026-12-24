#include "mikrobi/store/record_storage.hpp"

#include <algorithm>

namespace mikrobi::store {
using hal::Status;

Status RecordStorage::submit(const Job &job) noexcept {
    const auto op = job.request.operation;
    const auto generation = op.generation.value;
    if (generation == 0 || op.sequence == 0 || job.receiver.notify == nullptr ||
        !(job.buffer.handle == handle) || job.buffer.bytes == 0 ||
        job.buffer.bytes > buffer_.size()) {
        return Status::invalid;
    }
    if (generation <= retired_ || generation < latest_.generation.value) {
        return Status::stale;
    }
    if (generation == latest_.generation.value && op.sequence <= latest_.sequence) {
        return Status::invalid;
    }
    if (job.request.deadline.expired(clock_.now())) {
        return Status::timed_out;
    }
    if (job_.receiver.notify != nullptr) {
        return Status::busy;
    }
    latest_ = op;
    job_ = job;
    return Status::ok;
}

void RecordStorage::poll() noexcept {
    if (job_.receiver.notify == nullptr) {
        return;
    }
    auto status = Status::ok;
    std::size_t size = 0;
    if (job_.request.deadline.expired(clock_.now())) {
        status = Status::timed_out;
    } else if (job_.request.operation.generation.value <= retired_) {
        status = Status::cancelled;
    } else if (job_.writes) {
        size = job_.buffer.bytes;
        status = records_.write(job_.key, buffer_.data(), size);
    } else {
        status = records_.read(job_.key, buffer_.data(), job_.buffer.bytes, size);
    }
    const auto done = job_;
    job_ = {};
    done.receiver.notify(done.receiver.context,
                         {{done.request.operation, status},
                          done.buffer.handle,
                          status == Status::ok ? static_cast<std::uint32_t>(size) : 0});
}

void RecordStorage::cancel(hal::Generation through) noexcept {
    retired_ = std::max(retired_, through.value);
}

} // namespace mikrobi::store
