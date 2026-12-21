#include "file_storage.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

namespace mikrobi::host {

using hal::Status;

namespace {

bool earlier(hal::Operation left, hal::Operation right) noexcept {
    return left.generation.value != right.generation.value
               ? left.generation.value < right.generation.value
               : left.sequence < right.sequence;
}

} // namespace

std::unique_ptr<FileStorage> FileStorage::open(StorageConfig config, BufferPool &pool,
                                               const hal::MonotonicClock &clock) {
    auto root = RobotRoot::open(config.root);
    if (!root) {
        return nullptr;
    }
    auto flash = FlashRegion::open(*root, config.flash_bytes);
    if (!flash) {
        return nullptr;
    }
    return std::unique_ptr<FileStorage>(new FileStorage(
        std::move(*root), std::move(*flash), std::move(config.before_step), pool, clock));
}

FileStorage::FileStorage(RobotRoot root, FlashRegion flash, StorageHook before_step,
                         BufferPool &pool, const hal::MonotonicClock &clock)
    : root_(std::move(root)), flash_(std::move(flash)), before_step_(std::move(before_step)),
      clock_(clock), transfers_(admission_, &pool, transfer_capacity),
      erases_(admission_, nullptr, erase_capacity) {}

Status FileStorage::submit(const hal::Request &request, Transfer transfer, hal::Buffer buffer,
                           hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    return powered_ ? transfers_.submit(request, receiver, buffer, transfer, clock_.now())
                    : Status::unavailable;
}

Status FileStorage::read_record(hal::Request request, hal::RecordKey key, hal::Buffer output,
                                hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    return submit(request, {Kind::read_record, key.value}, output, receiver);
}

Status FileStorage::write_record(hal::Request request, hal::RecordKey key, hal::Buffer input,
                                 hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    return submit(request, {Kind::write_record, key.value}, input, receiver);
}

Status FileStorage::read_flash(hal::Request request, std::uint32_t offset, hal::Buffer output,
                               hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    return flash_.contains(offset, output.bytes)
               ? submit(request, {Kind::read_flash, offset}, output, receiver)
               : Status::invalid;
}

Status FileStorage::program_flash(hal::Request request, std::uint32_t offset, hal::Buffer input,
                                  hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    return flash_.contains(offset, input.bytes)
               ? submit(request, {Kind::program_flash, offset}, input, receiver)
               : Status::invalid;
}

Status FileStorage::erase_flash(hal::Request request, hal::FlashRange range,
                                hal::Receiver<hal::Completion> receiver) noexcept {
    if (!flash_.contains(range.offset, range.bytes)) {
        return Status::invalid;
    }
    if (range.offset % FlashRegion::sector_bytes != 0 ||
        range.bytes % FlashRegion::sector_bytes != 0) {
        return Status::unsupported;
    }
    return powered_ ? erases_.submit(request, receiver, {}, range, clock_.now())
                    : Status::unavailable;
}

void FileStorage::poll() noexcept {
    const auto now = clock_.now();
    transfers_.expire(now);
    erases_.expire(now);
    auto *transfer = transfers_.pending();
    auto *erase = erases_.pending();
    if (transfer != nullptr &&
        (erase == nullptr || earlier(transfer->request.operation, erase->request.operation))) {
        step(*transfer);
    } else if (erase != nullptr) {
        erase_next_sector(*erase);
    }
    if (!powered_) {
        const auto all = [](const auto &) { return true; };
        transfers_.finish_if(all, Status::unavailable, clock_.now());
        erases_.finish_if(all, Status::unavailable, clock_.now());
    }
    transfers_.dispatch();
    erases_.dispatch();
}

void FileStorage::cancel(hal::Generation through) noexcept {
    admission_.retire(through);
    transfers_.cancel(through, clock_.now());
    erases_.cancel(through, clock_.now());
}

// Every step observes its result with a fresh time, because the step itself takes time.
void FileStorage::step(Transfers::Entry &entry) noexcept {
    std::array<char, 16> name{};
    static_cast<void>(std::snprintf(name.data(), name.size(), "record-%08x",
                                    static_cast<unsigned>(entry.work.target)));
    hal::BufferCompletion event{};
    switch (entry.work.kind) {
    case Kind::read_record: {
        const auto status =
            root_.read(name.data(), transfers_.data(entry), entry.buffer.bytes, event.bytes);
        transfers_.finish(entry, status, clock_.now(), event);
        break;
    }
    case Kind::write_record:
        write_record_file(entry, name.data());
        break;
    case Kind::read_flash: {
        const auto status = flash_.read(entry.work.target, transfers_.data(entry),
                                        entry.buffer.bytes, entry.progress);
        event.bytes = entry.progress;
        transfers_.finish(entry, status, clock_.now(), event);
        break;
    }
    case Kind::program_flash:
        program_next_page(entry);
        break;
    }
}

void FileStorage::write_record_file(Transfers::Entry &entry, const char *name) noexcept {
    const auto guarded = [&](StorageStep step) {
        const auto fault = before_step_ ? before_step_(step) : StepFault::none;
        const auto late =
            step == StorageStep::publish && entry.request.deadline.expired(clock_.now());
        return fault == StepFault::none && late ? StepFault::expired : fault;
    };
    const auto result = root_.replace(name, transfers_.data(entry), entry.buffer.bytes, guarded);
    powered_ = !result.power_lost;
    if (result.status != Status::ok) {
        transfers_.finish(entry, result.status, clock_.now());
        return;
    }
    durability_faults_ += result.durable ? 0 : 1;
    hal::BufferCompletion event{};
    event.bytes = entry.buffer.bytes;
    transfers_.commit(entry, Status::ok, event); // Publication fixed the result.
}

void FileStorage::program_next_page(Transfers::Entry &entry) noexcept {
    const auto offset = entry.work.target + entry.progress;
    const auto count = std::min(entry.buffer.bytes - entry.progress,
                                FlashRegion::page_bytes - offset % FlashRegion::page_bytes);
    const auto status =
        flash_.program_page(offset, transfers_.data(entry) + entry.progress, count, before_step_);
    powered_ = status != Status::unavailable;
    if (status != Status::ok) {
        transfers_.finish(entry, status, clock_.now());
        return;
    }
    entry.progress += count;
    if (entry.progress == entry.buffer.bytes) {
        hal::BufferCompletion event{};
        event.bytes = entry.progress;
        transfers_.finish(entry, Status::ok, clock_.now(), event);
    }
}

void FileStorage::erase_next_sector(Erases::Entry &entry) noexcept {
    const auto status = flash_.erase_sector(entry.work.offset + entry.progress, before_step_);
    powered_ = status != Status::unavailable;
    entry.progress += FlashRegion::sector_bytes;
    if (status != Status::ok || entry.progress == entry.work.bytes) {
        erases_.finish(entry, status, clock_.now());
    }
}

} // namespace mikrobi::host
