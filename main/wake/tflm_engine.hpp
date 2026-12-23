#ifndef MIKROBI_MAIN_WAKE_TFLM_ENGINE_HPP
#define MIKROBI_MAIN_WAKE_TFLM_ENGINE_HPP

#include <array>
#include <cstdint>
#include <optional>

#include "frontend.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "wake/models.hpp"

namespace mikrobi::wake {

// The micro speech front end and the models of a table on TFLite Micro. Nothing here depends on
// the SDK. The object holds the arenas, so it is large: put it in PSRAM. Only `start` allocates,
// about 8 KiB for the front end.
class TflmEngine final : public Engine {
  public:
    TflmEngine() = default;
    ~TflmEngine() override;
    TflmEngine(const TflmEngine &) = delete;
    TflmEngine &operator=(const TflmEngine &) = delete;

    // Once. False: a model is not usable, and nothing else may be called.
    bool start(const Table &phrases) noexcept;
    std::size_t arena_used(unsigned model) const noexcept;

    unsigned models() const noexcept override { return count_; }
    bool hear(const Block &pcm) noexcept override;
    bool infer(unsigned model, float &probability) noexcept override;
    void reset() noexcept override;

  private:
    static constexpr unsigned channels = 40;
    static constexpr unsigned stride = 3; // Feature vectors per step.
    static constexpr std::size_t arena_bytes = 32 * 1024;
    using Resolver = tflite::MicroMutableOpResolver<13>;

    struct Runner {
        alignas(16) std::array<std::uint8_t, arena_bytes> arena;
        std::optional<tflite::MicroInterpreter> interpreter;
        TfLiteTensor *input = nullptr;
        TfLiteTensor *output = nullptr;
    };

    bool start_front_end() noexcept;
    bool start_model(Runner &runner, const Model &model) noexcept;

    Resolver resolver_;
    FrontendState front_{};
    std::array<Runner, max_models> runners_;
    std::array<std::int8_t, stride * channels> features_{};
    unsigned filled_ = 0; // Feature vectors.
    unsigned count_ = 0;
};

} // namespace mikrobi::wake

#endif
