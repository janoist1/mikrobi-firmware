#pragma once

#include "mikrobi/wire/event.hpp"

namespace mikrobi::wire {
// The answer to `GET /mikrobi/v1/release`, services-v1.0. The views borrow the reader and the
// input.
struct Manifest {
    Text id, board, layout, build_id, bootloader, app, pack, store;
    Count size{}, selection{};
    std::array<std::uint8_t, 32> digest{};
};

// Provision off stack.
class ManifestReader {
  public:
    // False unless every member of the schema is there and well-formed. Others are ignored.
    bool read(Text input, Manifest &out) noexcept;

  private:
    std::array<char, text_limit> strings_{};
    std::array<std::uint16_t, text_limit / 5> keys_{};
};
} // namespace mikrobi::wire
