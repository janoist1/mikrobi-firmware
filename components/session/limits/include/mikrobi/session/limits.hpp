#pragma once

#include "mikrobi/session/turn.hpp"

namespace mikrobi::session {

// The time and size limits of a turn that nobody else ends (PROTOCOL.md, flow control): 30 s of
// capture, 30 s to reply audio and 10 min per reply stream. Every robot, simulated or not, shares
// this decision. It reads the state of Turn, never changes it and holds no clock.
class Limits {
  public:
    // Finish the upload with `limit` once this much was sent. The voice path then takes from the
    // capture history only what still fits in the 30 s.
    static constexpr Count capture_samples = 16'000 * 30 - 16'000 / 2;
    static constexpr Clock capture_us = 30'000'000; // A microphone that delivers nothing.
    static constexpr Clock reply_us = 30'000'000;
    static constexpr Clock stream_us = 600'000'000;

    // Observe the turn once per pass of the owner, with one monotonic clock. True means that the
    // turn must be aborted now with Cause::timeout.
    bool expired(const State &state, Clock now) noexcept;
    // When the wait seen by the last expired() ends.
    std::optional<Clock> next_deadline() const noexcept;

  private:
    // A wait is one period, however many phases it passes through.
    struct Wait {
        Clock limit_us{}; // Zero while nothing is awaited here.
        Clock generation{};
        Count turn{}, stream{};
        bool operator==(const Wait &other) const noexcept;
    };
    static Wait wait_of(const State &state) noexcept;

    Wait wait_;
    Clock since_us_{};
};

} // namespace mikrobi::session
