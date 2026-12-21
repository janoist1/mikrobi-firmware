#ifndef MIKROBI_TEST_FW_008_STORAGE_FAKE_HPP
#define MIKROBI_TEST_FW_008_STORAGE_FAKE_HPP

#include "mikrobi/store/store.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace mikrobi::store::test {

using hal::Status;

struct Record {
    // One extra byte models a value that does not fit the caller's slot.
    std::array<std::uint8_t, record_capacity + 1> bytes{};
    std::uint32_t size = 0;
};

struct Media {
    std::array<Record, 2> slots{};
    std::uint32_t forbidden_calls = 0;
};

inline constexpr hal::Deadline deadline{{100}};
inline constexpr hal::Generation generation{1};
inline constexpr hal::BufferHandle handle{8, 2};

class StorageFake final : public hal::Storage {
  public:
    StorageFake(Media &media, RecordBuffer &pool) noexcept : media_(media), pool_(pool) {}

    Status read_record(hal::Request request, hal::RecordKey key, hal::Buffer output,
                       hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        return submit(request, key, output, receiver, false);
    }

    Status write_record(hal::Request request, hal::RecordKey key, hal::Buffer input,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        if (reject_writes) {
            return Status::busy;
        }
        staged_ = {};
        return submit(request, key, input, receiver, true);
    }

    // Poll steps: each staged byte, atomic publication, then terminal dispatch.
    // Power loss drops this object and all of its staged state, leaving only Media.
    void poll() noexcept override {
        if (receiver_.notify == nullptr) {
            return;
        }
        if (cancelled_ != Status::ok) {
            notify(cancelled_, 0);
        } else if (!writing_) {
            read();
        } else if (published_) {
            notify(Status::ok, buffer_.bytes);
        } else if (request_.deadline.expired({now_us})) {
            notify(Status::timed_out, 0);
        } else if (staged_.size < buffer_.bytes) {
            staged_.bytes[staged_.size] = pool_[staged_.size];
            ++staged_.size;
        } else {
            media_.slots[slot_] = staged_;
            published_ = true;
        }
    }

    void cancel(hal::Generation through) noexcept override {
        if (through.value < generation.value || retired_) {
            return;
        }
        retired_ = true;
        if (receiver_.notify != nullptr && !published_) {
            cancelled_ =
                request_.deadline.expired({now_us}) ? Status::timed_out : Status::cancelled;
        }
    }

    Status read_flash(hal::Request, std::uint32_t, hal::Buffer,
                      hal::Receiver<hal::BufferCompletion>) noexcept override {
        return forbidden();
    }

    Status program_flash(hal::Request, std::uint32_t, hal::Buffer,
                         hal::Receiver<hal::BufferCompletion>) noexcept override {
        return forbidden();
    }

    Status erase_flash(hal::Request, hal::FlashRange,
                       hal::Receiver<hal::Completion>) noexcept override {
        return forbidden();
    }

    std::uint32_t write_steps() const noexcept { return buffer_.bytes + 2; }
    std::uint64_t now_us = 0;
    bool reject_writes = false;
    bool fail_second_read = false;

  private:
    Status submit(const hal::Request &request, hal::RecordKey key, hal::Buffer buffer,
                  hal::Receiver<hal::BufferCompletion> receiver, bool writing) noexcept {
        if (retired_) {
            return Status::stale;
        }
        if (request.deadline.expired({now_us})) {
            return Status::timed_out;
        }
        if (!(buffer.handle == handle) || buffer.bytes > pool_.size() ||
            request.operation.generation.value != generation.value ||
            request.operation.sequence <= last_request_ || receiver.notify == nullptr ||
            receiver_.notify != nullptr) {
            return forbidden();
        }
        const auto key_it = std::find_if(slot_keys.begin(), slot_keys.end(), [&](auto candidate) {
            return candidate.value == key.value;
        });
        if (key_it == slot_keys.end()) {
            return forbidden();
        }
        slot_ = static_cast<std::size_t>(key_it - slot_keys.begin());
        last_request_ = request.operation.sequence;
        request_ = request;
        buffer_ = buffer;
        receiver_ = receiver;
        writing_ = writing;
        published_ = false;
        return Status::ok;
    }

    void read() noexcept {
        const auto &record = media_.slots[slot_];
        if (request_.deadline.expired({now_us})) {
            notify(Status::timed_out, 0);
        } else if (slot_ == 1 && fail_second_read) {
            notify(Status::io_error, 0);
        } else if (record.size > buffer_.bytes) {
            notify(Status::no_space, 0);
        } else if (record.size == 0) {
            notify(Status::not_found, 0);
        } else {
            std::copy_n(record.bytes.begin(), record.size, pool_.begin());
            notify(Status::ok, record.size);
        }
    }

    void notify(Status status, std::uint32_t bytes) noexcept {
        const auto receiver = receiver_;
        receiver_ = {};
        receiver.notify(receiver.context, {{request_.operation, status}, buffer_.handle, bytes});
    }

    Status forbidden() noexcept {
        ++media_.forbidden_calls;
        return Status::invalid;
    }

    Media &media_;
    RecordBuffer &pool_;
    Record staged_{};
    hal::Request request_{};
    hal::Buffer buffer_{};
    hal::Receiver<hal::BufferCompletion> receiver_{};
    std::uint64_t last_request_ = 0;
    std::size_t slot_ = 0;
    bool writing_ = false;
    bool published_ = false;
    bool retired_ = false;
    Status cancelled_ = Status::ok;
};

struct Session {
    explicit Session(Media &media, Revision revision = Revision::v2) noexcept
        : port(media, pool), store(port, generation, handle, pool, revision) {}

    RecordBuffer pool{};
    StorageFake port;
    Store store;
};

} // namespace mikrobi::store::test

#endif
