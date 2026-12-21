#ifndef MIKROBI_HOST_PLATFORM_STORAGE_FAULTS_HPP
#define MIKROBI_HOST_PLATFORM_STORAGE_FAULTS_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <random>

namespace mikrobi::host {

// Points where a scenario can interrupt storage. The first five commit one record in this order.
enum class StorageStep : std::uint8_t {
    create_temp,
    write_temp,
    sync_temp,
    publish,
    sync_root,
    program_page,
    erase_sector,
};

// io_error and no_space fail the step before it has an effect. power_loss leaves the step half
// done, drops file bytes that were not synced yet and disables the storage port for good. The
// scenario then drains and destroys the port and opens a new one on the same root. expired is
// reserved for the storage port itself.
enum class StepFault : std::uint8_t { none, io_error, no_space, power_loss, expired };

// Called immediately before each step. An empty hook injects nothing.
using StorageHook = std::function<StepFault(StorageStep)>;

// Inject one fault at the given step, counting from zero.
inline StorageHook storage_fault_at(std::size_t index, StepFault fault) {
    return [index, fault, step = std::size_t{0}](StorageStep) mutable {
        return step++ == index ? fault : StepFault::none;
    };
}

// The seed selects both the step, below `steps`, and the fault. mt19937 is identical everywhere.
inline StorageHook seeded_storage_fault(std::uint32_t seed, std::size_t steps) {
    std::mt19937 random(seed);
    const auto index = random() % steps;
    constexpr StepFault faults[] = {StepFault::io_error, StepFault::no_space,
                                    StepFault::power_loss};
    return storage_fault_at(index, faults[random() % 3]);
}

} // namespace mikrobi::host

#endif
