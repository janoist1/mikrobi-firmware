#ifndef MIKROBI_STORE_RECORD_HPP
#define MIKROBI_STORE_RECORD_HPP

#include "mikrobi/store/store.hpp"

namespace mikrobi::store::detail {

struct Decoded {
    Settings settings{};
    std::uint64_t sequence = 0;
    hal::Status status = hal::Status::corrupt;
    bool newer = false;
};

// Validate all fields written by this schema. A v1 writer requires default v2 fields.
bool valid(const Settings &settings, Revision revision) noexcept;
// Pre: valid settings, supported revision and nonzero sequence. Returns exact encoded extent.
std::uint32_t encode(RecordBuffer &record, const Settings &settings, Revision revision,
                     std::uint64_t sequence) noexcept;
// A valid newer envelope can be unsupported. Its sequence still fences older writers.
Decoded decode(const RecordBuffer &record, std::uint32_t bytes, Revision reader) noexcept;

} // namespace mikrobi::store::detail

#endif
