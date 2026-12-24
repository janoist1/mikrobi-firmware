#ifndef MIKROBI_UPDATE_IMAGE_HPP
#define MIKROBI_UPDATE_IMAGE_HPP

#include <cstddef>
#include <cstdint>

#include "mikrobi/update/journal.hpp"

namespace mikrobi::update {

enum class Kind : std::uint8_t {
    nothing, // The bootloader would not even look at it.
    own,
    foreign, // Any other app, above all the legacy release.
};

struct ImageHead {
    // Image header, header of the first segment, and the app description, which the SDK puts first.
    static constexpr std::size_t bytes = 24 + 8 + 256;

    Kind kind = Kind::nothing;
    Digest app{}; // The hash of the ELF file. It names the build.
};

// From the first ImageHead::bytes of a slot or a file.
ImageHead read_head(const std::uint8_t *data) noexcept;

} // namespace mikrobi::update

#endif
