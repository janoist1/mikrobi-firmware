#ifndef MIKROBI_WAKE_ENGINE_HPP
#define MIKROBI_WAKE_ENGINE_HPP

#include <array>
#include <cstdint>

namespace mikrobi::wake {

// 10 ms at 16 kHz.
using Block = std::array<std::int16_t, 160>;

// The feature front end and the streaming models behind it. It keeps the state of both and decides
// nothing. One owner. No allocation after its construction.
class Engine {
  public:
    virtual ~Engine() = default;
    virtual unsigned models() const noexcept = 0;
    // Takes the next block. True when it completes the input of the models, which share one stride.
    // Then run every model once, before the next block.
    virtual bool hear(const Block &pcm) noexcept = 0;
    // The probability of the phrase at this step, 0 to 1. False: the model failed.
    virtual bool infer(unsigned model, float &probability) noexcept = 0;
    // Forgets everything it heard.
    virtual void reset() noexcept = 0;
};

} // namespace mikrobi::wake

#endif
