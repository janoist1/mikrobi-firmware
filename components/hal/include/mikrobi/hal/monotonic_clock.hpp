#ifndef MIKROBI_HAL_MONOTONIC_CLOCK_HPP
#define MIKROBI_HAL_MONOTONIC_CLOCK_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

// Nondecreasing microseconds since an instance-local origin, including time spent asleep.
// The adapter extends hardware wrap. Composition resets the clock domain before uint64_t
// exhaustion. Owner task reads must be bounded and infallible. Value-only, with no callbacks,
// loaned buffers or cancellable work.
class MonotonicClock {
  public:
    virtual ~MonotonicClock() = default;
    virtual MonotonicTime now() const noexcept = 0;
};

} // namespace mikrobi::hal

#endif
