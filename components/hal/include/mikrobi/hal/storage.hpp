#ifndef MIKROBI_HAL_STORAGE_HPP
#define MIKROBI_HAL_STORAGE_HPP

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct RecordKey {
    std::uint32_t value{};
};

struct FlashRange {
    std::uint32_t offset{};
    std::uint32_t bytes{};
};

// One serialized queue for records and a composition-authorized inactive flash region.
// Deadlines are monotonic. Reads fill caller slots; writes borrow read-only input slots.
// Record write atomically publishes the complete value or retains the previous record.
// Cancel/expiry before publication prevents publication. Publication fixes the success
// result even if the notification is delivered later. Failed record reads report zero bytes.
// Flash read/program/erase are bounded and checkpointed at safe device units. Return any
// completed read/program prefix. Interrupted programs/erases can leave the inactive range
// partly modified; recover by verifying or erasing it before reuse. No range selects a boot
// slot. Follows AsyncPort ownership, contexts and cancellation. Additional failures:
// not_found, no_space, corrupt, unsupported (operation/alignment), io_error.
class Storage : public AsyncPort {
  public:
    virtual Status read_record(Request request, RecordKey key, Buffer output,
                               Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status write_record(Request request, RecordKey key, Buffer input,
                                Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status read_flash(Request request, std::uint32_t offset, Buffer output,
                              Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status program_flash(Request request, std::uint32_t offset, Buffer input,
                                 Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status erase_flash(Request request, FlashRange range,
                               Receiver<Completion> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
