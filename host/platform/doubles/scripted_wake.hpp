#ifndef MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_WAKE_HPP
#define MIKROBI_HOST_PLATFORM_DOUBLES_SCRIPTED_WAKE_HPP

#include <optional>
#include <vector>

#include "../operation_queue.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/wake_inference.hpp"
#include "outcome_script.hpp"

namespace mikrobi::host {

// Reports a hit for the block that contains a scripted sample position. It never looks at the
// PCM, so a hit is a scenario event and no evidence about a detector.
class ScriptedWake final : public hal::WakeInference {
  public:
    static constexpr std::uint32_t rate_hz = 16'000;
    static constexpr std::size_t block_capacity = 4;

    ScriptedWake(BufferPool &pool, const hal::MonotonicClock &clock)
        : clock_(clock), blocks_(admission_, &pool, block_capacity) {}

    void hit_at(hal::SamplePosition position, hal::WakeDetector detector) {
        hits_.push_back({position, detector});
    }
    OutcomeScript script;

    // A block that does not continue the previous one is invalid. The history restarts at any
    // position in a new generation, or when the latest accepted block failed. The failure of an
    // earlier block does not matter, because the blocks accepted after it start a new history.
    hal::Status infer(hal::Request request, hal::Buffer pcm, hal::SamplePosition first,
                      hal::SampleRate rate,
                      hal::Receiver<hal::WakeResult> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

  private:
    struct Block : ScriptedWork {
        hal::SamplePosition first{};
        hal::SamplePosition through{};
    };
    struct Hit {
        hal::SamplePosition position{};
        hal::WakeDetector detector{};
    };
    const hal::MonotonicClock &clock_;
    Admission admission_;
    OperationQueue<hal::WakeResult, Block> blocks_;
    std::vector<Hit> hits_;
    hal::Operation newest_{};                        // The latest accepted block.
    std::optional<hal::SamplePosition> history_end_; // Where it ends, unless it failed.
};

} // namespace mikrobi::host

#endif
