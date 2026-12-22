#ifndef MIKROBI_HOST_PLATFORM_OPERATION_QUEUE_HPP
#define MIKROBI_HOST_PLATFORM_OPERATION_QUEUE_HPP

#include <algorithm>
#include <cstddef>
#include <optional>
#include <type_traits>
#include <vector>

#include "buffer_pool.hpp"
#include "mikrobi/hal/camera.hpp"
#include "mikrobi/hal/types.hpp"
#include "mikrobi/hal/wake_inference.hpp"

namespace mikrobi::host {

// The AsyncPort operation ID rules, shared by all queues of one port.
class Admission {
  public:
    hal::Status check(const hal::Request &request, hal::MonotonicTime now) const noexcept {
        const auto operation = request.operation;
        const auto generation = operation.generation.value;
        if (generation == 0 || operation.sequence == 0) {
            return hal::Status::invalid;
        }
        if (generation <= retired_ || generation < newest_.generation.value) {
            return hal::Status::stale;
        }
        if (generation == newest_.generation.value && operation.sequence <= newest_.sequence) {
            return hal::Status::invalid;
        }
        return request.deadline.expired(now) ? hal::Status::timed_out : hal::Status::ok;
    }
    void accept(hal::Operation operation) noexcept { newest_ = operation; }
    void retire(hal::Generation through) noexcept { retired_ = std::max(retired_, through.value); }

    // Accepting a generation makes all older ones stale. A fence in a newer generation than the
    // live stream or link (zero for none) therefore has to close it. Otherwise the stream could no
    // longer be used but would still block the next connect.
    static bool strands(hal::Operation operation, std::uint64_t live,
                        hal::Generation closes) noexcept {
        return operation.generation.value > live && live > closes.value;
    }

  private:
    hal::Operation newest_{};
    std::uint64_t retired_ = 0;
};

template <typename Event> constexpr bool nests_transfer() noexcept {
    return std::is_same_v<Event, hal::CameraFrame> || std::is_same_v<Event, hal::WakeResult>;
}

// Deduces a const event as well.
template <typename Event> auto &completion_of(Event &event) noexcept {
    using Plain = std::remove_const_t<Event>;
    if constexpr (std::is_same_v<Plain, hal::Completion>) {
        return event;
    } else if constexpr (nests_transfer<Plain>()) {
        return event.transfer.result;
    } else {
        return event.result;
    }
}

// Bounded operations of one event type.
// - submit either rejects without side effects or accepts and loans the buffer.
// - An accepted entry gets one outcome. The first one wins, later attempts change nothing.
// - Failure events carry no payload apart from the entry's reported progress.
// - dispatch releases the loan, removes the entry and then runs the callback, once per entry.
// - All entries are dispatched before destruction.
template <typename Event, typename Work> class OperationQueue {
  public:
    struct Entry {
        hal::Request request{};
        hal::Receiver<Event> receiver{};
        hal::Buffer buffer{};
        Work work{};
        std::uint32_t progress = 0;
        std::optional<Event> outcome{};
    };

    // Ports without buffers pass a null pool.
    OperationQueue(Admission &admission, BufferPool *pool, std::size_t capacity)
        : admission_(admission), pool_(pool), capacity_(capacity) {
        entries_.reserve(capacity);
    }
    ~OperationQueue() { MIKROBI_INVARIANT(entries_.empty()); }
    OperationQueue(const OperationQueue &) = delete;
    OperationQueue &operator=(const OperationQueue &) = delete;

    hal::Status submit(const hal::Request &request, hal::Receiver<Event> receiver,
                       hal::Buffer buffer, Work work, hal::MonotonicTime now) noexcept {
        if (receiver.notify == nullptr || (pool_ != nullptr && !pool_->valid(buffer))) {
            return hal::Status::invalid;
        }
        const auto admitted = admission_.check(request, now);
        if (admitted != hal::Status::ok) {
            return admitted;
        }
        if (entries_.size() == capacity_) {
            return hal::Status::busy;
        }
        if (pool_ != nullptr && !pool_->acquire(buffer.handle)) {
            return hal::Status::invalid;
        }
        admission_.accept(request.operation);
        entries_.push_back({request, receiver, buffer, std::move(work), 0, std::nullopt});
        return hal::Status::ok;
    }

    // The oldest entry without an outcome, or null.
    Entry *pending() noexcept {
        const auto found = std::find_if(entries_.begin(), entries_.end(),
                                        [](const Entry &entry) { return !entry.outcome; });
        return found == entries_.end() ? nullptr : &*found;
    }

    // The latest accepted entry. Valid right after a successful submit.
    Entry &newest() noexcept { return entries_.back(); }

    // True once nothing of these generations is left to deliver. Callbacks do not call back into
    // the port, so for the caller this includes the return of the last callback.
    bool drained(hal::Generation through) const noexcept {
        return std::none_of(entries_.begin(), entries_.end(), [through](const Entry &entry) {
            return entry.request.operation.generation.value <= through.value;
        });
    }

    // Visit the entries whose outcome is not delivered yet, in submission order.
    template <typename Visit> void visit_outcomes(Visit visit) const noexcept {
        for (const auto &entry : entries_) {
            if (entry.outcome) {
                visit(entry, completion_of(*entry.outcome).status);
            }
        }
    }

    std::uint8_t *data(const Entry &entry) noexcept {
        return pool_->port_data(entry.buffer.handle);
    }

    // Fix the outcome observed at `now`. A result observed at or after the deadline times out.
    // Returns the outcome that counts, so an adapter can keep what a late result did not deliver.
    static hal::Status finish(Entry &entry, hal::Status status, hal::MonotonicTime now,
                              const Event &event = {}) noexcept {
        return commit(entry, entry.request.deadline.expired(now) ? hal::Status::timed_out : status,
                      event);
    }

    // Fix an outcome that already took effect, regardless of the deadline.
    static hal::Status commit(Entry &entry, hal::Status status, Event event = {}) noexcept {
        if (entry.outcome) {
            return completion_of(*entry.outcome).status;
        }
        if (status != hal::Status::ok) {
            event = Event{};
        }
        completion_of(event) = {entry.request.operation, status};
        if constexpr (std::is_same_v<Event, hal::BufferCompletion>) {
            event.buffer = entry.buffer.handle;
            event.bytes = status == hal::Status::ok ? event.bytes : entry.progress;
        } else if constexpr (nests_transfer<Event>()) {
            event.transfer.buffer = entry.buffer.handle;
        }
        entry.outcome = event;
        return status;
    }

    // Finish every pending entry that satisfies the predicate.
    template <typename Predicate>
    void finish_if(Predicate selected, hal::Status status, hal::MonotonicTime now) noexcept {
        for (auto &entry : entries_) {
            if (!entry.outcome && selected(entry)) {
                finish(entry, status, now);
            }
        }
    }

    void expire(hal::MonotonicTime now) noexcept {
        finish_if([now](const Entry &entry) { return entry.request.deadline.expired(now); },
                  hal::Status::timed_out, now);
    }

    void cancel(hal::Generation through, hal::MonotonicTime now) noexcept {
        finish_if(
            [through](const Entry &entry) {
                return entry.request.operation.generation.value <= through.value;
            },
            hal::Status::cancelled, now);
    }

    void dispatch() noexcept {
        for (std::size_t index = 0; index < entries_.size();) {
            if (!entries_[index].outcome) {
                ++index;
                continue;
            }
            const auto receiver = entries_[index].receiver;
            const auto event = *entries_[index].outcome;
            if (pool_ != nullptr) {
                pool_->release(entries_[index].buffer.handle);
            }
            entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(index));
            receiver.notify(receiver.context, event);
        }
    }

  private:
    Admission &admission_;
    BufferPool *pool_;
    std::size_t capacity_;
    std::vector<Entry> entries_;
};

} // namespace mikrobi::host

#endif
