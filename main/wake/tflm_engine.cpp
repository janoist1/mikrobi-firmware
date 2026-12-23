// Ported in part from micro_wake_word.cc of xiaozhi-esp32, MIT, see LICENSE-xiaozhi-MIT.txt: the
// settings of the front end, the scale of the features and the set-up of the interpreter.
#include "wake/tflm_engine.hpp"

#include <algorithm>
#include <cmath>

#include "frontend_util.h"
#include "tensorflow/lite/micro/micro_allocator.h"
#include "tensorflow/lite/micro/micro_resource_variable.h"
#include "tensorflow/lite/micro/schema/schema_generated.h"

namespace mikrobi::wake {
namespace {

constexpr int resource_variables = 20;

FrontendConfig front_config() noexcept {
    FrontendConfig config;
    FrontendFillConfigWithDefaults(&config);
    // The models were trained with these.
    config.window.size_ms = 30;
    config.window.step_size_ms = 10;
    config.filterbank.num_channels = 40;
    config.filterbank.lower_band_limit = 125.0F;
    config.filterbank.upper_band_limit = 7500.0F;
    config.noise_reduction.smoothing_bits = 10;
    config.noise_reduction.even_smoothing = 0.025F;
    config.noise_reduction.odd_smoothing = 0.06F;
    config.noise_reduction.min_signal_remaining = 0.05F;
    config.pcan_gain_control.enable_pcan = 1;
    config.pcan_gain_control.strength = 0.95F;
    config.pcan_gain_control.offset = 80.0F;
    config.pcan_gain_control.gain_bits = 21;
    config.log_scale.enable_log = 1;
    config.log_scale.scale_shift = 6;
    return config;
}

// 666 is the feature that the training mapped to the top of int8.
std::int8_t quantize(std::uint16_t feature) noexcept {
    const auto scaled = (std::int32_t{feature} * 256 + 333) / 666 - 128;
    return static_cast<std::int8_t>(std::clamp<std::int32_t>(scaled, -128, 127));
}

} // namespace

TflmEngine::~TflmEngine() { FrontendFreeStateContents(&front_); }

bool TflmEngine::start_front_end() noexcept {
    const auto config = front_config();
    return FrontendPopulateState(&config, &front_, 16'000) != 0;
}

bool TflmEngine::start_model(Runner &runner, const Model &model) noexcept {
    if (model.data == nullptr || model.rule.window < 1 || model.rule.window > max_window) {
        return false;
    }
    flatbuffers::Verifier verifier(model.data, model.size);
    if (!tflite::VerifyModelBuffer(verifier)) {
        return false;
    }
    const auto *graph = tflite::GetModel(model.data);
    if (graph->version() != TFLITE_SCHEMA_VERSION) {
        return false;
    }
    auto *allocator = tflite::MicroAllocator::Create(runner.arena.data(), runner.arena.size());
    auto *variables = allocator == nullptr
                          ? nullptr
                          : tflite::MicroResourceVariables::Create(allocator, resource_variables);
    if (variables == nullptr) {
        return false;
    }
    runner.interpreter.emplace(graph, resolver_, allocator, variables);
    auto &interpreter = *runner.interpreter;
    if (interpreter.AllocateTensors() != kTfLiteOk || interpreter.inputs_size() != 1 ||
        interpreter.outputs_size() != 1) {
        return false;
    }
    runner.input = interpreter.input(0);
    runner.output = interpreter.output(0);
    return runner.input->type == kTfLiteInt8 && runner.input->bytes == features_.size() &&
           runner.output->type == kTfLiteUInt8 && runner.output->bytes == 1 &&
           std::isfinite(runner.output->params.scale) && runner.output->params.scale > 0;
}

bool TflmEngine::start(const Table &phrases) noexcept {
    const bool operators =
        resolver_.AddCallOnce() == kTfLiteOk && resolver_.AddVarHandle() == kTfLiteOk &&
        resolver_.AddReshape() == kTfLiteOk && resolver_.AddReadVariable() == kTfLiteOk &&
        resolver_.AddStridedSlice() == kTfLiteOk && resolver_.AddConcatenation() == kTfLiteOk &&
        resolver_.AddAssignVariable() == kTfLiteOk && resolver_.AddConv2D() == kTfLiteOk &&
        resolver_.AddDepthwiseConv2D() == kTfLiteOk && resolver_.AddSplitV() == kTfLiteOk &&
        resolver_.AddFullyConnected() == kTfLiteOk && resolver_.AddLogistic() == kTfLiteOk &&
        resolver_.AddQuantize() == kTfLiteOk;
    if (!operators || phrases.count == 0 || phrases.count > max_models || !start_front_end()) {
        return false;
    }
    for (unsigned i = 0; i < phrases.count; ++i) {
        if (!start_model(runners_[i], phrases.models[i])) {
            return false;
        }
    }
    count_ = phrases.count;
    reset();
    return true;
}

std::size_t TflmEngine::arena_used(unsigned model) const noexcept {
    return runners_[model].interpreter->arena_used_bytes();
}

bool TflmEngine::hear(const Block &pcm) noexcept {
    std::size_t used = 0;
    const auto out = FrontendProcessSamples(&front_, pcm.data(), pcm.size(), &used);
    if (out.size != channels) { // The first window is not full yet.
        return false;
    }
    std::transform(out.values, out.values + channels, features_.begin() + filled_ * channels,
                   quantize);
    filled_ = (filled_ + 1) % stride;
    return filled_ == 0;
}

bool TflmEngine::infer(unsigned model, float &probability) noexcept {
    auto &runner = runners_[model];
    std::copy(features_.begin(), features_.end(), runner.input->data.int8);
    if (runner.interpreter->Invoke() != kTfLiteOk) {
        return false;
    }
    const auto &scale = runner.output->params;
    probability = std::clamp(static_cast<float>(runner.output->data.uint8[0] - scale.zero_point) *
                                 scale.scale,
                             0.0F, 1.0F);
    return true;
}

void TflmEngine::reset() noexcept {
    FrontendReset(&front_);
    filled_ = 0;
    for (unsigned i = 0; i < count_; ++i) {
        runners_[i].interpreter->Reset(); // Of an allocated graph, so it cannot fail.
    }
}

} // namespace mikrobi::wake
