#ifndef MIKROBI_HARNESS_MODEL_RUNNER_HPP
#define MIKROBI_HARNESS_MODEL_RUNNER_HPP

#include <cstdint>
#include <random>
#include <sstream>
#include <vector>

#include <doctest.h>

namespace harness {

// Subject contract. Start a fresh adapter per seed. step(event, port) delivers one input
// and pumps ready work on the injected clock. Return the resulting observable state.
// Every attempted effect, even a rejected retry, must cross port in order. Never pass a
// subject-maintained count. Neither the port nor the input may escape the step.
// The oracle independently checks state, invariants and the entire trace after each input.
enum class Effect {
    open,
    upload,
    play,
    fence,
    cancel,
    cancelled,
    close,
    hello,
    stage,
    select,
    valid,
    persist,
    reserve,
    greeting,
    notify,
    listen_close,
    playout,
    tool,
    receive,
    progress
};
struct Attempt {
    Effect effect{};
    unsigned id = 0;
    unsigned detail = 0;
    unsigned played = 0;
    bool operator==(const Attempt &other) const {
        return effect == other.effect && id == other.id && detail == other.detail &&
               played == other.played;
    }
};

class Port {
  public:
    void operator()(Attempt attempt) { entries_.push_back(attempt); }
    const std::vector<Attempt> &attempts() const { return entries_; }

  private:
    std::vector<Attempt> entries_;
};

inline std::ostream &operator<<(std::ostream &out, const Port &port) {
    constexpr const char *names[] = {"open",         "upload",  "play",    "fence",    "cancel",
                                     "cancelled",    "close",   "hello",   "stage",    "select",
                                     "valid",        "persist", "reserve", "greeting", "notify",
                                     "listen_close", "playout", "tool",    "receive",  "progress"};
    out << "[";
    for (const auto &a : port.attempts()) {
        out << names[static_cast<unsigned>(a.effect)] << "(" << a.id << "," << a.detail << ","
            << a.played << ") ";
    }
    return out << "]";
}

// Explicit modulo keeps the sequence identical on libc++ and libstdc++.
struct Draws {
    std::mt19937 engine;
    unsigned below(unsigned limit) { return static_cast<unsigned>(engine() % limit); }
};

// First disagreement is the shortest failing prefix. A zero length means success.
// Only event generation draws from random. A shorter replay consumes the same prefix.
// Each generated abort includes subsequent pump steps, including at the end of a run.
template <class Machine, class Subject>
unsigned first_failure(unsigned seed, unsigned steps, Subject &subject,
                       std::ostream *failure = nullptr) {
    Machine oracle;
    Draws random{std::mt19937(seed)};
    unsigned index = 0;
    auto matches = [&](const auto &event) {
        Port expected, observed;
        const auto next = oracle.step(event, expected);
        const auto actual = subject.step(event, observed);
        const bool ok =
            next.invariant() && actual == next && expected.attempts() == observed.attempts();
        if (!ok && failure) {
            *failure << "seed=" << seed << " step=" << index + 1 << " event=" << event
                     << " expected state=" << next << " trace=" << expected
                     << " actual state=" << actual << " trace=" << observed;
        }
        return ok;
    };
    for (; index < steps; ++index) {
        const auto event = oracle.generate(random);
        if (!matches(event) || !follow_up(event, matches)) {
            return index + 1;
        }
    }
    return 0;
}

template <class Machine, class Subject = typename Machine::Subject>
void run_model(unsigned seed, unsigned steps) {
    Subject subject;
    std::ostringstream failure;
    const auto prefix = first_failure<Machine>(seed, steps, subject, &failure);
    INFO(failure.str());
    REQUIRE(prefix == 0);
}

} // namespace harness
#endif
