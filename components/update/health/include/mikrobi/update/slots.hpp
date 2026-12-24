#ifndef MIKROBI_UPDATE_SLOTS_HPP
#define MIKROBI_UPDATE_SLOTS_HPP

#include <array>
#include <cstddef>
#include <cstdint>

#include "mikrobi/hal/types.hpp"

namespace mikrobi::update {

// What the boot selection says about a slot. `none` if no entry names it.
enum class SlotState : std::uint8_t { none, fresh, pending, valid, invalid, aborted };

struct SlotView {
    std::uint8_t running{};
    std::array<SlotState, 2> state{};
    // The bootloader has a confirmed and complete image in the other slot.
    bool can_return{};

    SlotState own() const noexcept { return state[running]; }
    SlotState other() const noexcept { return state[1U - running]; }
    std::uint8_t spare() const noexcept { return static_cast<std::uint8_t>(1U - running); }
};

// The two app slots and the boot selection. There is no way to name another part of the flash, and
// writes go to the slot that does not run. Every call blocks, and a write stops both cores for
// some milliseconds.
class Slots {
  public:
    virtual ~Slots() = default;

    virtual hal::Status look(SlotView &view) noexcept = 0;
    virtual std::uint32_t capacity() const noexcept = 0;
    virtual hal::Status read(std::uint8_t slot, std::uint32_t offset, std::uint8_t *output,
                             std::size_t size) noexcept = 0;

    // A new image from its first byte, in pieces. `finish` checks it as the bootloader will.
    // `abandon` is always allowed.
    virtual hal::Status begin() noexcept = 0;
    virtual hal::Status write(const std::uint8_t *input, std::size_t size) noexcept = 0;
    virtual hal::Status finish() noexcept = 0;
    virtual void abandon() noexcept = 0;

    // The next start tries the other slot, once.
    virtual hal::Status select_other() noexcept = 0;
    // The running image stays from now on.
    virtual hal::Status confirm_running() noexcept = 0;
    // The next start goes to the other slot, which has to be confirmed. Changes nothing if it is
    // not. The caller restarts.
    virtual hal::Status reject_running() noexcept = 0;
};

} // namespace mikrobi::update

#endif
