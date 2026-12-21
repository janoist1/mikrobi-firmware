#ifndef MIKROBI_HOST_PLATFORM_DOUBLES_OUTCOME_SCRIPT_HPP
#define MIKROBI_HOST_PLATFORM_DOUBLES_OUTCOME_SCRIPT_HPP

#include <algorithm>
#include <cstdint>
#include <deque>
#include <limits>
#include <random>
#include <vector>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/types.hpp"

namespace mikrobi::host {

// How a scripted device answers one accepted operation: after a delay, with this status.
struct Outcome {
    hal::Status status = hal::Status::ok;
    std::uint64_t delay_us = 0;
};

// Outcomes for the next accepted operations of one double. When it runs out, operations succeed
// at the next poll.
class OutcomeScript {
  public:
    void push(Outcome outcome) { outcomes_.push_back(outcome); }

    // Append `count` outcomes with delays up to max_delay_us. Each status is drawn from
    // `statuses`, so repeat ok to make failures rarer. mt19937 is identical on every platform.
    // Without statuses nothing is appended.
    void push_seeded(std::uint32_t seed, std::size_t count, std::uint32_t max_delay_us,
                     const std::vector<hal::Status> &statuses) {
        if (statuses.empty()) {
            return;
        }
        std::mt19937 random(seed);
        for (std::size_t index = 0; index < count; ++index) {
            const auto status = statuses[random() % statuses.size()];
            push({status, random() % (std::uint64_t{max_delay_us} + 1)});
        }
    }

    Outcome next() {
        if (outcomes_.empty()) {
            return {};
        }
        const auto outcome = outcomes_.front();
        outcomes_.pop_front();
        return outcome;
    }

  private:
    std::deque<Outcome> outcomes_;
};

// Base of the queue payload of every double: the scripted answer and when it is due.
struct ScriptedWork {
    hal::Status status = hal::Status::ok;
    std::uint64_t ready_us = 0;
};

inline ScriptedWork scripted_work(Outcome outcome, hal::MonotonicTime now) noexcept {
    const auto room = std::numeric_limits<std::uint64_t>::max() - now.us;
    return {outcome.status, now.us + std::min(outcome.delay_us, room)};
}

// Time out what is due, then answer the ready operations in submission order. `produce` fills the
// event of an operation that the script lets succeed and may still return a failure. `fail` sees
// the scripted failures. Time is read again around each answer, because answering takes time.
template <typename Event, typename Queue, typename Produce, typename Fail>
void answer_ready(Queue &queue, const hal::MonotonicClock &clock, Produce produce,
                  Fail fail) noexcept {
    for (;;) {
        const auto now = clock.now();
        queue.expire(now);
        auto *entry = queue.pending();
        if (entry == nullptr || now.us < entry->work.ready_us) {
            return;
        }
        Event event{};
        auto status = entry->work.status;
        if (status == hal::Status::ok) {
            status = produce(*entry, event);
        } else {
            fail(status);
        }
        queue.finish(*entry, status, clock.now(), event);
    }
}

template <typename Event, typename Queue, typename Produce>
void answer_ready(Queue &queue, const hal::MonotonicClock &clock, Produce produce) noexcept {
    answer_ready<Event>(queue, clock, produce, [](hal::Status) noexcept {});
}

} // namespace mikrobi::host

#endif
