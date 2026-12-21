#include "mikrobi/store/store.hpp"

#include "mikrobi/contract/contract.hpp"
#include "record.hpp"

#include <algorithm>
#include <limits>

namespace mikrobi::store {

namespace {

constexpr auto max_sequence = std::numeric_limits<std::uint64_t>::max();

void count(std::uint32_t &counter) noexcept {
    if (counter != std::numeric_limits<std::uint32_t>::max()) {
        ++counter;
    }
}

} // namespace

Store::Store(hal::Storage &port, hal::Generation generation, hal::BufferHandle handle,
             RecordBuffer &buffer, Revision reader) noexcept
    : port_(port), buffer_(buffer), generation_(generation), handle_(handle), reader_(reader) {
    MIKROBI_REQUIRE(generation_.value != 0);
    MIKROBI_REQUIRE(reader_ == Revision::v1 || reader_ == Revision::v2);
}

hal::Status Store::load(hal::Deadline deadline) noexcept {
    if (busy()) {
        return hal::Status::busy;
    }
    ready_ = false;
    pending_ = {};
    saw_invalid_ = false;
    newer_schema_sequence_ = 0;
    deadline_ = deadline;
    phase_ = Phase::read_a;
    return submit(0, record_capacity);
}

hal::Status Store::save(const Settings &proposed, hal::Deadline deadline) noexcept {
    if (busy()) {
        return hal::Status::busy;
    }
    if (!ready_) {
        return finish(hal::Status::unavailable);
    }
    if (read_only_) {
        return finish(hal::Status::unsupported);
    }
    if (!detail::valid(proposed, reader_)) {
        return finish(hal::Status::invalid);
    }
    if (current_.sequence == max_sequence) {
        return finish(hal::Status::no_space);
    }
    const auto slot = current_.sequence == 0 ? 0U : 1U - current_.slot;
    pending_ = {proposed, current_.sequence + 1, slot};
    MIKROBI_INVARIANT(pending_.sequence > current_.sequence);
    MIKROBI_INVARIANT(current_.sequence == 0 || pending_.slot != current_.slot);
    const auto bytes = detail::encode(buffer_, pending_.settings, reader_, pending_.sequence);
    deadline_ = deadline;
    phase_ = Phase::write;
    return submit(slot, bytes);
}

void Store::poll() noexcept {
    if (busy()) {
        port_.poll();
    }
    // Submit the second read after poll returns, outside the HAL callback.
    if (phase_ == Phase::next_read) {
        phase_ = Phase::read_b;
        submit(1, record_capacity);
    }
}

hal::Status Store::submit(std::size_t slot, std::uint32_t bytes) noexcept {
    MIKROBI_REQUIRE(phase_ == Phase::read_a || phase_ == Phase::read_b || phase_ == Phase::write);
    MIKROBI_REQUIRE(slot < slot_keys.size() && bytes > 0 && bytes <= buffer_.size());
    if (operation_sequence_ == max_sequence) {
        return finish(hal::Status::no_space);
    }
    const hal::Request request{{generation_, ++operation_sequence_}, deadline_};
    const hal::Buffer descriptor{handle_, bytes};
    const hal::Receiver<hal::BufferCompletion> receiver{this, complete};
    const auto result = phase_ == Phase::write
                            ? port_.write_record(request, slot_keys[slot], descriptor, receiver)
                            : port_.read_record(request, slot_keys[slot], descriptor, receiver);
    return result == hal::Status::ok ? result : finish(result);
}

hal::Status Store::finish(hal::Status result) noexcept {
    diagnostics_.last_result = result;
    phase_ = Phase::idle;
    return result;
}

void Store::complete(void *context, const hal::BufferCompletion &event) noexcept {
    auto &store = *static_cast<Store *>(context);
    MIKROBI_REQUIRE(event.result.operation ==
                    (hal::Operation{store.generation_, store.operation_sequence_}));
    MIKROBI_REQUIRE(event.buffer == store.handle_);
    if (store.phase_ == Phase::write) {
        if (event.result.status == hal::Status::ok) {
            MIKROBI_INVARIANT(store.pending_.sequence > store.current_.sequence);
            store.current_ = store.pending_;
            count(store.diagnostics_.commits);
        }
        store.finish(event.result.status);
    } else {
        store.complete_read(event);
    }
}

void Store::complete_read(const hal::BufferCompletion &event) noexcept {
    MIKROBI_REQUIRE(phase_ == Phase::read_a || phase_ == Phase::read_b);
    auto result = event.result.status;
    if (result != hal::Status::ok && result != hal::Status::not_found &&
        result != hal::Status::corrupt && result != hal::Status::no_space) {
        finish(result);
        return;
    }
    if (result == hal::Status::ok) {
        const auto read = detail::decode(buffer_, event.bytes, reader_);
        result = read.status;
        if (read.newer) {
            newer_schema_sequence_ = std::max(newer_schema_sequence_, read.sequence);
        }
        if (result == hal::Status::ok && read.sequence > pending_.sequence) {
            pending_ = {read.settings, read.sequence, phase_ == Phase::read_a ? 0U : 1U};
        }
    }
    // For a read into the full settings capacity, no_space means an oversized record.
    if (result != hal::Status::ok && result != hal::Status::not_found) {
        saw_invalid_ = true;
        count(diagnostics_.rejected_records);
    }
    if (phase_ == Phase::read_a) {
        phase_ = Phase::next_read;
        return;
    }

    current_ = pending_;
    read_only_ = newer_schema_sequence_ != 0 && newer_schema_sequence_ >= current_.sequence;
    ready_ = true;
    count(diagnostics_.loads);
    if (current_.sequence != 0) {
        finish(hal::Status::ok);
    } else if (read_only_) {
        finish(hal::Status::unsupported);
    } else {
        finish(saw_invalid_ ? hal::Status::corrupt : hal::Status::not_found);
    }
}

} // namespace mikrobi::store
