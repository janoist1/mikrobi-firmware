#ifndef MIKROBI_MAIN_WAKE_MODELS_HPP
#define MIKROBI_MAIN_WAKE_MODELS_HPP

#include <cstddef>
#include <cstdint>

#include "mikrobi/wake/detector.hpp"

namespace mikrobi::wake {

// One phrase: a streaming int8 model for TFLite Micro, 16-byte aligned, and its rule.
struct Model {
    const std::uint8_t *data = nullptr;
    std::size_t size = 0;
    Rule rule;
};
struct Table {
    const Model *models = nullptr;
    unsigned count = 0;
};
// In the order of the detectors on the wire: model_a, model_b. Empty in this repository.
extern const Table table;

} // namespace mikrobi::wake

#endif
