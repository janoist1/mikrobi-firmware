#ifndef MIKROBI_NET_NVS_RECORDS_HPP
#define MIKROBI_NET_NVS_RECORDS_HPP

#include "mikrobi/store/record_storage.hpp"

namespace mikrobi::net {

// Whether this firmware may write to the settings partition of the earlier one. The owner decides,
// see docs/evidence/FW-024.md. While it is false, nothing opens that partition to write.
inline constexpr bool keep_settings = false;

// The records of this firmware in a namespace of its own, in the settings partition that it shares
// with the earlier firmware. Entries of others are never read or changed here, and nothing ever
// erases the partition.
//
// NVS is open during a call only, so it takes no memory in between, and NvsText still works. A read
// uses the read-only way of NvsText. A write needs a store that opened read-only without a repair
// and has room to spare, because the earlier firmware erases everything if it finds a full one.
//
// For the task that also uses NvsText, with an internal stack.
class NvsRecords final : public store::Records {
  public:
    hal::Status read(hal::RecordKey key, std::uint8_t *output, std::size_t capacity,
                     std::size_t &size) noexcept override;
    hal::Status write(hal::RecordKey key, const std::uint8_t *input,
                      std::size_t size) noexcept override;
};

} // namespace mikrobi::net

#endif
