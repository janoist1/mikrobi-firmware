#ifndef MIKROBI_UPDATE_BOOT_HPP
#define MIKROBI_UPDATE_BOOT_HPP

#include "mikrobi/update/journal.hpp"
#include "mikrobi/update/slots.hpp"

namespace mikrobi::update {

// Why the chip started, as far as it says something about an image.
enum class Cause : std::uint8_t {
    ordinary,  // Power, a cable or anything else from outside.
    restarted, // An image asked for it.
    crashed,   // Panic, watchdog, brownout.
};

// What the running image is.
enum class Role : std::uint8_t {
    confirmed,
    update_trial, // The one from the stored selection. Only this one may confirm itself.
    cable_trial,  // On trial without such a record. Any restart ends it.
    unmanaged,    // The boot selection does not know it, or knows nothing good.
};
const char *text(Role role) noexcept; // For the start log.

struct Verdict {
    Role role = Role::unmanaged;
    // The image before this one failed or was sent back, and this one took over just now.
    bool took_over{};
    // This image ended the previous run itself, so it must not start again without a person.
    bool hold = true;
    // The same, if the new journal cannot be stored. Without the record every later crash would
    // look like the first one.
    bool hold_unless_stored = true;
    Journal journal{}; // To be stored if `news`.
    bool news{};
};

// The whole decision, without any effect. `app` is the name of the running image, see
// Journal::app.
Verdict judge(Cause cause, const SlotView &slots, const Digest &app,
              const Journal &journal) noexcept;

struct Boot {
    Role role = Role::unmanaged;
    bool took_over{};
    bool hold{};
};
// Judges with a loaded ledger and stores the result. Once per start.
Boot settle(Cause cause, const SlotView &slots, const Digest &app, Ledger &ledger) noexcept;

} // namespace mikrobi::update

#endif
