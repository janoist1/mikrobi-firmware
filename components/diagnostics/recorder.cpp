#include "mikrobi/diagnostics/recorder.hpp"

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::diag {

static_assert((slot_count & (slot_count - 1)) == 0, "positions wrap at 2^32");

namespace {

constexpr Event origin_event(Origin origin) noexcept {
    switch (origin) {
    case Origin::boot:
        return Event::reset;
    case Origin::wake:
        return Event::wake_detected;
    case Origin::button:
        return Event::button_received;
    case Origin::resume:
        break;
    }
    return Event::resume_requested;
}

} // namespace

// The number in a slot is the position that may write it next. One more means that it can be read.
Recorder::Recorder(Slots *slots, std::uint32_t first) noexcept
    : slots_(slots), head_(first), tail_(first) {
    if (slots_ != nullptr) {
        for (std::uint32_t i = 0; i < slot_count; ++i) {
            (*slots_)[(first + i) % slot_count].turn.store(first + i, std::memory_order_relaxed);
        }
    }
}

Attempt Recorder::begin(Origin origin, hal::MonotonicTime at) noexcept {
    const Attempt attempt{attempts_.fetch_add(1, std::memory_order_relaxed) + 1};
    // The reader compares the losses at both ends of the turn.
    put({at.us, attempt.value, lost(), Entry::Kind::begin, static_cast<std::uint8_t>(origin)});
    mark(attempt, origin_event(origin), at);
    return attempt;
}

void Recorder::mark(Attempt attempt, Event event, hal::MonotonicTime at) noexcept {
    MIKROBI_REQUIRE(event != Event::queue_sampled);
    if (event != Event::queue_sampled) {
        put({at.us, attempt.value, 0, Entry::Kind::mark, static_cast<std::uint8_t>(event)});
    }
}

void Recorder::endpoint(Attempt attempt, hal::MonotonicTime at) noexcept {
    put({at.us, attempt.value, 0, Entry::Kind::endpoint, 0});
}

void Recorder::queue_age(Attempt attempt, std::uint32_t age_us, hal::MonotonicTime at) noexcept {
    put({at.us, attempt.value, age_us, Entry::Kind::queue_age, 0});
}

void Recorder::watch(Count what) noexcept {
    watched_.fetch_or(1U << static_cast<std::uint32_t>(what), std::memory_order_relaxed);
}

bool Recorder::watched(Count what) const noexcept {
    return (watched_.load(std::memory_order_relaxed) >> static_cast<std::uint32_t>(what) & 1U) != 0;
}

void Recorder::count(Attempt attempt, Count what, std::uint32_t amount) noexcept {
    const auto index = static_cast<std::uint8_t>(what);
    MIKROBI_REQUIRE(index < count_count);
    totals_[index].fetch_add(amount, std::memory_order_relaxed);
    put({0, attempt.value, amount, Entry::Kind::count, index});
}

void Recorder::finish(Attempt attempt, Outcome outcome) noexcept {
    put({0, attempt.value, 0, Entry::Kind::finish, static_cast<std::uint8_t>(outcome)});
}

std::uint32_t Recorder::total(Count what) const noexcept {
    return totals_[static_cast<std::size_t>(what)].load(std::memory_order_relaxed);
}

void Recorder::put(const Entry &entry) noexcept {
    if (slots_ == nullptr) {
        return;
    }
    auto position = tail_.load(std::memory_order_relaxed);
    for (;;) {
        auto &slot = (*slots_)[position % slot_count];
        const auto turn = slot.turn.load(std::memory_order_acquire);
        if (turn == position) {
            // This fails only when another writer took the position, so someone always gets on.
            if (tail_.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
                slot.entry = entry;
                slot.turn.store(position + 1, std::memory_order_release);
                return;
            }
        } else if (turn - position > UINT32_MAX / 2) { // Behind: the reader has not freed it yet.
            lost_.fetch_add(1, std::memory_order_release);
            return;
        } else {
            position = tail_.load(std::memory_order_relaxed);
        }
    }
}

bool Recorder::take(Entry &entry) noexcept {
    if (slots_ == nullptr) {
        return false;
    }
    auto &slot = (*slots_)[head_ % slot_count];
    if (slot.turn.load(std::memory_order_acquire) != head_ + 1) {
        return false;
    }
    entry = slot.entry;
    slot.turn.store(head_ + slot_count, std::memory_order_release);
    ++head_;
    return true;
}

} // namespace mikrobi::diag
