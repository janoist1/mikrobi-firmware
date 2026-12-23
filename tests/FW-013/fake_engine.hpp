#ifndef MIKROBI_TESTS_FAKE_ENGINE_HPP
#define MIKROBI_TESTS_FAKE_ENGINE_HPP

#include <array>

#include "mikrobi/wake/engine.hpp"

namespace mikrobi::test {

// Steps every third block, like the real models. The first sample of the third block says what the
// models answer: model 0 for a positive one, model 1 for a negative one, in thousandths.
class FakeEngine final : public wake::Engine {
  public:
    explicit FakeEngine(unsigned count = 2) : count_(count) {}
    unsigned models() const noexcept override { return count_; }
    bool hear(const wake::Block &pcm) noexcept override {
        last = pcm;
        ++blocks;
        filled_ = (filled_ + 1) % 3;
        return filled_ == 0;
    }
    bool infer(unsigned model, float &probability) noexcept override {
        const auto said = static_cast<float>(last[0]) / 1000.0F;
        probability = model == 0 ? said : -said;
        probability = probability < 0 ? 0 : probability;
        return !broken;
    }
    void reset() noexcept override {
        filled_ = 0;
        ++resets;
    }

    wake::Block last{};
    unsigned blocks = 0, resets = 0;
    bool broken = false;

  private:
    unsigned count_;
    unsigned filled_ = 0;
};

} // namespace mikrobi::test

#endif
