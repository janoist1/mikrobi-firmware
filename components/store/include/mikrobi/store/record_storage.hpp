#ifndef MIKROBI_STORE_RECORD_STORAGE_HPP
#define MIKROBI_STORE_RECORD_STORAGE_HPP

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/store/store.hpp"

#include <cstddef>
#include <cstdint>

namespace mikrobi::store {

// Small records of the platform. Both calls block, and a write publishes all of the bytes or
// nothing.
class Records {
  public:
    virtual ~Records() = default;
    // The results of hal::Storage. `size` counts on ok only.
    virtual hal::Status read(hal::RecordKey key, std::uint8_t *output, std::size_t capacity,
                             std::size_t &size) noexcept = 0;
    virtual hal::Status write(hal::RecordKey key, const std::uint8_t *input,
                              std::size_t size) noexcept = 0;
};

// The storage port for a Store on such records, with one operation at a time. The record call runs
// inside `poll`, so poll it only from a task that may wait for the flash. It has no flash ranges.
class RecordStorage final : public hal::Storage {
  public:
    static constexpr hal::BufferHandle handle{1, 0}; // The one buffer.

    RecordStorage(Records &records, RecordBuffer &buffer, const hal::MonotonicClock &clock) noexcept
        : records_(records), buffer_(buffer), clock_(clock) {}

    hal::Status read_record(hal::Request request, hal::RecordKey key, hal::Buffer output,
                            hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        return submit({request, key, output, receiver, false});
    }
    hal::Status write_record(hal::Request request, hal::RecordKey key, hal::Buffer input,
                             hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        return submit({request, key, input, receiver, true});
    }
    hal::Status read_flash(hal::Request, std::uint32_t, hal::Buffer,
                           hal::Receiver<hal::BufferCompletion>) noexcept override {
        return hal::Status::unsupported;
    }
    hal::Status program_flash(hal::Request, std::uint32_t, hal::Buffer,
                              hal::Receiver<hal::BufferCompletion>) noexcept override {
        return hal::Status::unsupported;
    }
    hal::Status erase_flash(hal::Request, hal::FlashRange,
                            hal::Receiver<hal::Completion>) noexcept override {
        return hal::Status::unsupported;
    }
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    struct Job {
        hal::Request request{};
        hal::RecordKey key{};
        hal::Buffer buffer{};
        hal::Receiver<hal::BufferCompletion> receiver{}; // Set while there is a job.
        bool writes = false;
    };
    hal::Status submit(const Job &job) noexcept;

    Records &records_;
    RecordBuffer &buffer_;
    const hal::MonotonicClock &clock_;
    Job job_{};
    hal::Operation latest_{};
    std::uint64_t retired_ = 0;
};

} // namespace mikrobi::store

#endif
