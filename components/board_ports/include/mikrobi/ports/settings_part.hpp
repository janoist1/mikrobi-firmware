#ifndef MIKROBI_PORTS_SETTINGS_PART_HPP
#define MIKROBI_PORTS_SETTINGS_PART_HPP

#include "mikrobi/ports/robot.hpp"
#include "mikrobi/store/record_storage.hpp"

namespace mikrobi::ports {

// What the robot remembers over a restart, today the volume. For the session task: a write stops
// both cores for some milliseconds, now and then for the time of one flash erase, so it waits until
// the robot is silent and hears nobody. Without a readable store the robot just does not remember.
// Without `keep` it never touches the records, and each start has the first volume.
class SettingsPart {
  public:
    SettingsPart(store::Records &records, const hal::MonotonicClock &clock, Shared &shared,
                 bool keep) noexcept
        : clock_(clock), shared_(shared), storage_(records, buffer_, clock), keep_(keep) {}

    void poll() noexcept;
    store::Diagnostics diagnostics() const noexcept { return store_.diagnostics(); }

  private:
    // After the last step of the button, so that one turn is one write.
    static constexpr std::uint64_t settle_us = 3'000'000;
    static constexpr std::uint64_t again_us = 600'000'000; // After a failure.
    static constexpr std::uint64_t limit_us = 5'000'000;

    void loaded() noexcept;

    const hal::MonotonicClock &clock_;
    Shared &shared_;
    store::RecordBuffer buffer_{};
    store::RecordStorage storage_;
    store::Store store_{storage_, {1}, store::RecordStorage::handle, buffer_};
    const bool keep_;
    enum class Phase : std::uint8_t { fresh, loading, ready } phase_ = Phase::fresh;
    std::uint8_t seen_ = 0;
    std::uint64_t due_us_ = 0;
};

} // namespace mikrobi::ports

#endif
