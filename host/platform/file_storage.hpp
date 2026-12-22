#ifndef MIKROBI_HOST_PLATFORM_FILE_STORAGE_HPP
#define MIKROBI_HOST_PLATFORM_FILE_STORAGE_HPP

#include <memory>
#include <string>

#include "flash_region.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/storage.hpp"
#include "operation_queue.hpp"
#include "robot_root.hpp"

namespace mikrobi::host {

struct StorageConfig {
    std::string root;              // See RobotRoot::open. There is no default location.
    std::uint32_t flash_bytes = 0; // Size of the inactive region, whole sectors.
    StorageHook before_step{};     // Scripted faults.
};

// hal::Storage over one robot root. Each poll performs at most one step in submission order: a
// complete record operation, one flash read, one flash page or one flash sector. Cancellation and
// deadlines take effect between steps. A record also checks its deadline right before
// publication. Once published it reports ok, even if the deadline has passed since or the modelled
// directory sync fails.
//
// Each step does bounded but synchronous local file I/O inside poll, and the host kernel may take
// its time over it. This double therefore proves outcomes and their order, not latency. An
// adapter for the device has to run flash work outside the owner context.
class FileStorage final : public hal::Storage {
  public:
    static constexpr std::size_t transfer_capacity = 4;
    static constexpr std::size_t erase_capacity = 2;

    // Null if the root or the flash file is refused. Pool and clock must outlive the port.
    static std::unique_ptr<FileStorage> open(StorageConfig config, BufferPool &pool,
                                             const hal::MonotonicClock &clock);

    hal::Status read_record(hal::Request request, hal::RecordKey key, hal::Buffer output,
                            hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status write_record(hal::Request request, hal::RecordKey key, hal::Buffer input,
                             hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status read_flash(hal::Request request, std::uint32_t offset, hal::Buffer output,
                           hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status program_flash(hal::Request request, std::uint32_t offset, hal::Buffer input,
                              hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status erase_flash(hal::Request request, hal::FlashRange range,
                            hal::Receiver<hal::Completion> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

    // Published records that a power loss could still have taken back.
    std::uint32_t durability_faults() const noexcept { return durability_faults_; }
    // False after a simulated power loss. Every submission is then unavailable.
    bool powered() const noexcept { return powered_; }

  private:
    enum class Kind : std::uint8_t { read_record, write_record, read_flash, program_flash };
    struct Transfer {
        Kind kind{};
        std::uint32_t target{}; // Record key or flash offset.
    };
    using Transfers = OperationQueue<hal::BufferCompletion, Transfer>;
    using Erases = OperationQueue<hal::Completion, hal::FlashRange>;

    FileStorage(RobotRoot root, FlashRegion flash, StorageHook before_step, BufferPool &pool,
                const hal::MonotonicClock &clock);

    hal::Status submit(const hal::Request &request, Transfer transfer, hal::Buffer buffer,
                       hal::Receiver<hal::BufferCompletion> receiver) noexcept;
    void step(Transfers::Entry &entry) noexcept;
    void write_record_file(Transfers::Entry &entry, const char *name) noexcept;
    void program_next_page(Transfers::Entry &entry) noexcept;
    void erase_next_sector(Erases::Entry &entry) noexcept;

    RobotRoot root_;
    FlashRegion flash_;
    StorageHook before_step_;
    const hal::MonotonicClock &clock_;
    Admission admission_;
    Transfers transfers_;
    Erases erases_;
    std::uint32_t durability_faults_ = 0;
    bool powered_ = true;
};

} // namespace mikrobi::host

#endif
