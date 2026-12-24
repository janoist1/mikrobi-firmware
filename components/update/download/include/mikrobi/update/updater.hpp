#ifndef MIKROBI_UPDATE_UPDATER_HPP
#define MIKROBI_UPDATE_UPDATER_HPP

#include <array>
#include <string_view>

#include "mikrobi/update/boot.hpp"
#include "mikrobi/update/fetch.hpp"
#include "mikrobi/update/image.hpp"
#include "mikrobi/wire/manifest.hpp"

namespace mikrobi::update {

class Hash { // SHA-256.
  public:
    virtual ~Hash() = default;
    virtual void begin() noexcept = 0;
    virtual void add(const std::uint8_t *data, std::size_t size) noexcept = 0;
    // False if anything went wrong since `begin`.
    virtual bool finish(Digest &digest) noexcept = 0;
};

// Why there is no update, for the log, the screen and the server. See docs/UPDATE.md.
enum class Refusal : std::uint8_t {
    none,
    records_off,    // This firmware may not keep records.
    records_failed, // They cannot be read or written.
    unconfirmed,    // The running image is on trial, or the boot selection is unclear.
    conversation,
    power,
    memory,
    server,       // No usable answer about a release.
    manifest,     // Malformed.
    incompatible, // For another board, layout or reader.
    changed,      // Another file under the same selection.
    legacy,       // The other slot holds an image that is not ours.
    transfer,     // From here on it costs a try.
    image,        // No Mikrobi app for this chip.
    digest,
    flash,
};
const char *text(Refusal refusal) noexcept;

struct Conditions {
    static constexpr std::uint8_t unmeasured = 255;
    // First guesses. The bench has to confirm both.
    static constexpr std::uint8_t least_percent = 40;
    static constexpr std::uint32_t least_memory = 40 * 1024; // The floor of the scorecard.

    bool talking{};
    bool external{}; // Power over the cable.
    std::uint8_t percent = unmeasured;
    std::uint32_t free_internal{};
};
Refusal obstacle(const Conditions &conditions) noexcept;

// What a manifest has to say word for word. The composition knows it, see docs/UPDATE.md. The texts
// live as long as the updater.
struct Suits {
    std::string_view board, layout, bootloader, app, pack, store;
};

// Asks for a release, loads it into the other slot and selects it for the next start. One bounded
// step per poll, but a step can wait for the flash. For one task, off the stack. The caller gives
// it a quiet robot: no voice session, no sound. It never restarts the chip.
class Updater {
  public:
    static constexpr std::size_t chunk = 4096;                                        // A sector.
    static constexpr std::uint64_t release_us = 5'000'000, artifact_us = 300'000'000; // H1.

    struct Parts {
        Fetch &fetch;
        Slots &slots;
        Hash &hash;
        Ledger &ledger;
        store::Records &records; // For the permission.
    };
    explicit Updater(const Parts &parts, const Suits &suits) noexcept
        : fetch_(parts.fetch), slots_(parts.slots), hash_(parts.hash), ledger_(parts.ledger),
          records_(parts.records), suits_(suits) {}

    // False: refused, and nothing was asked.
    bool start(const Conditions &conditions) noexcept;
    void poll(const Conditions &conditions) noexcept;

    bool active() const noexcept { return step_ != Step::rest && step_ != Step::due; }
    // The new image is selected. Restart soon.
    bool restart_due() const noexcept { return step_ == Step::due; }
    // Of the latest run. `none` also if there was nothing to do.
    Refusal refusal() const noexcept { return refusal_; }
    // Of the download, in percent.
    unsigned progress() const noexcept;
    // The server wants nobody to ask before that.
    std::uint32_t retry_s() const noexcept { return retry_s_; }

  private:
    enum class Step : std::uint8_t { rest, asking, comparing, fetching, checking, leaving, due };

    void ask() noexcept;
    void consider() noexcept;
    bool suitable(const wire::Manifest &manifest) const noexcept;
    void compare() noexcept;
    void prepare() noexcept;
    void load() noexcept;
    bool store_chunk() noexcept;
    void loaded() noexcept;
    void check() noexcept;
    void select() noexcept;
    enum class Read : std::uint8_t { more, whole, failed };
    Read hash_slot(std::uint8_t slot, Digest &digest) noexcept;
    void hash_from_start(Step next) noexcept;
    void leave(Refusal refusal) noexcept;
    void spend(Refusal refusal) noexcept;

    Fetch &fetch_;
    Slots &slots_;
    Hash &hash_;
    Ledger &ledger_;
    store::Records &records_;
    const Suits suits_;

    Step step_ = Step::rest;
    Refusal refusal_ = Refusal::none;
    std::uint32_t retry_s_ = 0;
    SlotView view_{};
    wire::ManifestReader reader_;
    std::array<char, 65> id_{};
    Artifact file_{}; // The one that the server offers now.
    Digest app_{};
    std::uint32_t done_ = 0; // Bytes written or hashed.
    std::size_t used_ = 0;   // Of the buffer.
    alignas(4) std::array<std::uint8_t, wire::text_limit> buffer_{};
};

} // namespace mikrobi::update

#endif
