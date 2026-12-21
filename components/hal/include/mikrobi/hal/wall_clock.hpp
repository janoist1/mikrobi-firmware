#ifndef MIKROBI_HAL_WALL_CLOCK_HPP
#define MIKROBI_HAL_WALL_CLOCK_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct WallTime {
    // Signed microseconds since the Unix UTC epoch, ignoring leap seconds.
    std::int64_t unix_us{};
};

// Bounded snapshot of trustworthy UTC from the owner task. It may jump. Status is ok or
// clock_unknown; leave output unchanged when unknown. No deadlines use this clock. Value
// output only, with no callbacks, loaned buffers or cancellable work.
class WallClock {
  public:
    virtual ~WallClock() = default;
    virtual Status read(WallTime &output) const noexcept = 0;
};

} // namespace mikrobi::hal

#endif
