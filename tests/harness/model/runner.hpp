#ifndef MIKROBI_HARNESS_MODEL_RUNNER_HPP
#define MIKROBI_HARNESS_MODEL_RUNNER_HPP

#include <cstdint>
#include <random>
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
    persist
};
struct Attempt {
    Effect effect{};
    unsigned id = 0;
    unsigned detail = 0;
    bool operator==(const Attempt &other) const {
        return effect == other.effect && id == other.id && detail == other.detail;
    }
};

class Port {
  public:
    void operator()(Attempt attempt) { entries_.push_back(attempt); }
    const std::vector<Attempt> &attempts() const { return entries_; }

  private:
    std::vector<Attempt> entries_;
};

// Explicit modulo keeps the sequence identical on libc++ and libstdc++.
struct Draws {
    std::mt19937 engine;
    unsigned below(unsigned limit) { return static_cast<unsigned>(engine() % limit); }
};

// First disagreement is the shortest failing prefix. A zero length means success.
// Only event generation draws from random. A shorter replay consumes the same prefix.
// Each generated abort includes subsequent pump steps, including at the end of a run.
template <class Machine, class Subject>
unsigned first_failure(unsigned seed, unsigned steps, Subject &subject) {
    Machine oracle;
    Draws random{std::mt19937(seed)};
    auto matches = [&](auto event) {
        Port expected, observed;
        const auto next = oracle.step(event, expected);
        const auto actual = subject.step(event, observed);
        return next.invariant() && actual == next && expected.attempts() == observed.attempts();
    };
    for (unsigned index = 0; index < steps; ++index) {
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
    const auto prefix = first_failure<Machine>(seed, steps, subject);
    INFO("seed=" << seed << " first failing step (1-based)=" << prefix);
    REQUIRE(prefix == 0);
}

} // namespace harness
#endif
