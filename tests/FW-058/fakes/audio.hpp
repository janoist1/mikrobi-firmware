#ifndef MIKROBI_TEST_AUDIO_HPP
#define MIKROBI_TEST_AUDIO_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/audio_capture.hpp"
#include "mikrobi/hal/audio_playback.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

namespace mikrobi::test {

using hal::Buffer;
using hal::CapturedAudio;
using hal::Generation;
using hal::Operation;
using hal::PlayedAudio;
using hal::Receiver;
using hal::Request;
using hal::SamplePosition;
using hal::Status;

constexpr Request make_request(std::uint64_t generation, std::uint64_t sequence,
                               std::uint64_t due_us) noexcept {
    return {{{generation}, sequence}, {{due_us}}};
}

class SteppedClock final : public hal::MonotonicClock {
  public:
    hal::MonotonicTime now() const noexcept override { return now_; }
    void set(std::uint64_t us) noexcept {
        MIKROBI_REQUIRE(us >= now_.us);
        if (us >= now_.us) {
            now_ = {us};
        }
    }

  private:
    hal::MonotonicTime now_{};
};

// A slot starts core-owned. Acquire needs a valid core-owned slot. While loaned, only
// the accepting port may access it. Release needs a loaned slot and restores core access.
class Pool {
  public:
    static constexpr std::size_t frames = 8;
    static constexpr std::uint16_t id = 1;
    using Pcm = std::array<std::int16_t, frames>;

    static constexpr Buffer buffer(std::uint16_t slot) noexcept {
        return {{id, slot}, frames * sizeof(std::int16_t)};
    }

    bool valid(Buffer span) const noexcept {
        return span.handle.pool == id && span.handle.slot < slots_.size() && span.bytes > 0 &&
               span.bytes <= buffer(0).bytes && span.bytes % hal::pcm16_frame_bytes == 0;
    }

    bool owned_by_core(std::uint16_t slot) const noexcept {
        return slot < slots_.size() && !slots_[slot].loaned;
    }

    std::int16_t read_core(std::uint16_t slot, std::size_t index) const noexcept {
        const auto valid_index = owned_by_core(slot) && index < frames;
        MIKROBI_REQUIRE(valid_index);
        return valid_index ? slots_[slot].samples[index] : 0;
    }

    void write_core(std::uint16_t slot, std::size_t index, std::int16_t value) noexcept {
        const auto valid_index = owned_by_core(slot) && index < frames;
        MIKROBI_REQUIRE(valid_index);
        if (valid_index) {
            slots_[slot].samples[index] = value;
        }
    }

  private:
    template <typename Event, std::size_t Capacity> friend class AudioQueue;
    friend struct PoolTestAccess;

    bool acquire(std::uint16_t slot) noexcept {
        MIKROBI_REQUIRE(owned_by_core(slot));
        if (!owned_by_core(slot)) {
            return false;
        }
        slots_[slot].loaned = true;
        return true;
    }

    void release(std::uint16_t slot) noexcept {
        MIKROBI_REQUIRE(is_loaned(slot));
        if (is_loaned(slot)) {
            slots_[slot].loaned = false;
        }
    }

    Pcm *driver_samples(std::uint16_t slot) noexcept {
        MIKROBI_REQUIRE(is_loaned(slot));
        return is_loaned(slot) ? &slots_[slot].samples : nullptr;
    }

    struct Slot {
        Pcm samples{};
        bool loaned = false;
    };

    bool is_loaned(std::uint16_t slot) const noexcept {
        return slot < slots_.size() && slots_[slot].loaned;
    }

    std::array<Slot, 3> slots_{};
};

template <typename Event, std::size_t Capacity> class AudioQueue {
  public:
    AudioQueue(Pool &pool, const hal::MonotonicClock &clock) noexcept
        : pool_(pool), clock_(clock) {}
    ~AudioQueue() {
        for (const auto &slot : slots_) {
            MIKROBI_INVARIANT(!slot.has_value());
        }
    }
    AudioQueue(const AudioQueue &) = delete;
    AudioQueue &operator=(const AudioQueue &) = delete;

    // Admission transfers one pool slot to this queue. Each accepted operation lives
    // in exactly one entry until poll returns the loan. A terminal outcome is immutable.
    // The local driver may complete or access a pending operation only once it owns it.
    Status submit(const Request &request, Buffer buffer, Receiver<Event> receiver,
                  Event event) noexcept {
        const auto operation = request.operation;
        const auto gen = operation.generation.value;
        if (gen == 0 || operation.sequence == 0 || receiver.notify == nullptr ||
            !pool_.valid(buffer)) {
            return Status::invalid;
        }
        if (gen <= retired_ || gen < newest_.generation.value) {
            return Status::stale;
        }
        if (gen == newest_.generation.value && operation.sequence <= newest_.sequence) {
            return Status::invalid;
        }
        if (request.deadline.expired(clock_.now())) {
            return Status::timed_out;
        }
        if (count_ == Capacity) {
            return Status::busy;
        }
        if (!pool_.acquire(buffer.handle.slot)) {
            return Status::invalid;
        }
        event.transfer = {{operation, Status::ok}, buffer.handle, buffer.bytes};
        slots_[wrap_index(head_ + count_)] = Entry{request.deadline, receiver, event, false};
        ++count_;
        newest_ = operation;
        return Status::ok;
    }

    // Only the ready prefix may return to the core. A younger operation can commit
    // earlier, but retains its loan until every preceding callback has run.
    void poll() noexcept {
        while (count_ != 0) {
            auto &slot = slots_[head_];
            if (!slot->terminal && slot->deadline.expired(clock_.now())) {
                finish(*slot, Status::timed_out);
            }
            if (!slot->terminal) {
                return;
            }
            const auto event = slot->event;
            const auto receiver = slot->receiver;
            pool_.release(event.transfer.buffer.slot);
            slot.reset();
            head_ = wrap_index(head_ + 1);
            --count_;
            receiver.notify(receiver.context, event);
        }
    }

    void cancel(Generation through) noexcept {
        if (through.value <= retired_) {
            return;
        }
        retired_ = through.value;
        for (auto &slot : slots_) {
            if (slot && !slot->terminal &&
                slot->event.transfer.result.operation.generation.value <= retired_) {
                finish(*slot, Status::cancelled);
            }
        }
    }

    // Hardware ingress can receive a callback after its slot has been reused.
    // The full operation identity decides whether it reaches terminal dispatch.
    void late_completion(Operation operation) noexcept {
        if (auto *entry = pending(operation)) {
            finish(*entry, Status::ok);
        }
    }

    bool write_sample(Operation operation, std::size_t index, std::int16_t value) noexcept {
        auto *pcm = driver_samples(operation, index);
        if (pcm == nullptr) {
            return false;
        }
        (*pcm)[index] = value;
        return true;
    }

    std::optional<std::int16_t> read_sample(Operation operation, std::size_t index) noexcept {
        const auto *pcm = driver_samples(operation, index);
        if (pcm == nullptr) {
            return std::nullopt;
        }
        return (*pcm)[index];
    }

    void complete(Operation operation, Status status, SamplePosition first = {}) noexcept {
        auto *entry = pending(operation);
        MIKROBI_REQUIRE(entry != nullptr);
        if (entry != nullptr) {
            if constexpr (std::is_same_v<Event, CapturedAudio>) {
                entry->event.first = first;
            }
            finish(*entry, status);
        }
    }

  private:
    static constexpr std::size_t wrap_index(std::size_t index) noexcept {
        return index < Capacity ? index : index - Capacity;
    }

    struct Entry {
        hal::Deadline deadline{};
        Receiver<Event> receiver{};
        Event event{};
        bool terminal = false;
    };

    Entry *pending(Operation operation) noexcept {
        const auto slot =
            std::find_if(slots_.begin(), slots_.end(), [operation](const auto &entry) {
                return entry && !entry->terminal &&
                       entry->event.transfer.result.operation == operation;
            });
        return slot == slots_.end() ? nullptr : &slot->value();
    }

    Pool::Pcm *driver_samples(Operation operation, std::size_t index) noexcept {
        const auto *entry = pending(operation);
        const auto valid_index =
            entry != nullptr && index < entry->event.transfer.bytes / hal::pcm16_frame_bytes;
        MIKROBI_REQUIRE(valid_index);
        return valid_index ? pool_.driver_samples(entry->event.transfer.buffer.slot) : nullptr;
    }

    void finish(Entry &entry, Status status) const noexcept {
        auto &event = entry.event;
        event.transfer.result.status =
            entry.deadline.expired(clock_.now()) ? Status::timed_out : status;
        if (event.transfer.result.status != Status::ok) {
            event.transfer.bytes = 0;
            if constexpr (std::is_same_v<Event, CapturedAudio>) {
                event.frames = {};
                event.first = {};
            } else {
                event.rendered = {};
            }
        }
        entry.terminal = true;
    }

    Pool &pool_;
    const hal::MonotonicClock &clock_;
    std::array<std::optional<Entry>, Capacity> slots_{};
    std::size_t head_ = 0;
    std::size_t count_ = 0;
    Operation newest_{};
    std::uint64_t retired_ = 0;
};

class CaptureFake final : public hal::AudioCapture {
  public:
    CaptureFake(Pool &pool, const hal::MonotonicClock &clock) noexcept : queue_(pool, clock) {}

    Status capture(Request request, Buffer buffer, hal::SampleRate rate,
                   Receiver<CapturedAudio> receiver) noexcept override {
        if (rate.hz != 16'000) {
            return Status::unsupported;
        }
        return queue_.submit(request, buffer, receiver,
                             {{}, {}, {buffer.bytes / hal::pcm16_frame_bytes}});
    }
    void poll() noexcept override { queue_.poll(); }
    void cancel(Generation through) noexcept override { queue_.cancel(through); }
    void complete(Operation operation, SamplePosition first, Status status = Status::ok) noexcept {
        queue_.complete(operation, status, first);
    }
    void late_completion(Operation operation) noexcept { queue_.late_completion(operation); }
    bool write_sample(Operation operation, std::size_t index, std::int16_t value) noexcept {
        return queue_.write_sample(operation, index, value);
    }

  private:
    AudioQueue<CapturedAudio, 2> queue_;
};

class PlaybackFake final : public hal::AudioPlayback {
  public:
    PlaybackFake(Pool &pool, const hal::MonotonicClock &clock) noexcept : queue_(pool, clock) {}

    Status play(Request request, hal::AudioBlock block,
                Receiver<PlayedAudio> receiver) noexcept override {
        if (block.rate.hz != 16'000) {
            return Status::unsupported;
        }
        if (!block.valid_extent()) {
            return Status::invalid;
        }
        return queue_.submit(request, block.pcm, receiver, {{}, block.frames});
    }
    void poll() noexcept override { queue_.poll(); }
    void cancel(Generation through) noexcept override { queue_.cancel(through); }
    void complete(Operation operation) noexcept { queue_.complete(operation, Status::ok); }
    std::optional<std::int16_t> read_sample(Operation operation, std::size_t index) noexcept {
        return queue_.read_sample(operation, index);
    }

  private:
    AudioQueue<PlayedAudio, 1> queue_;
};

template <typename Event> struct Events {
    std::array<Event, 8> values{};
    std::size_t count = 0;

    static void append(void *context, const Event &event) noexcept {
        auto &events = *static_cast<Events *>(context);
        MIKROBI_INVARIANT(events.count < events.values.size());
        if (events.count < events.values.size()) {
            events.values[events.count] = event;
            ++events.count;
        }
    }

    Receiver<Event> receiver() noexcept { return {this, append}; }

    const Event *find(Operation operation) const noexcept {
        const auto *end = values.data() + count;
        const auto *found = std::find_if(values.data(), end, [operation](const Event &event) {
            return event.transfer.result.operation == operation;
        });
        return found == end ? nullptr : found;
    }
};

struct AudioFixture {
    SteppedClock clock;
    Pool pool;
    CaptureFake capture{pool, clock};
    Events<CapturedAudio> events;

    Status submit(const Request &request, std::uint16_t slot) noexcept {
        return capture.capture(request, pool.buffer(slot), {16'000}, events.receiver());
    }
};

} // namespace mikrobi::test

#endif
