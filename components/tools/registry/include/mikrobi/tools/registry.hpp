#ifndef MIKROBI_TOOLS_REGISTRY_HPP
#define MIKROBI_TOOLS_REGISTRY_HPP

#include <array>
#include <cstdint>
#include <optional>

#include "mikrobi/wire/event.hpp"

namespace mikrobi::tools {

struct State {
    std::uint8_t volume{};                 // In percent, as it sounds.
    std::optional<std::uint8_t> battery{}; // In percent. Empty without a measurement.
    bool charging = false; // The cable supplies the robot. A full battery looks the same.
};

// Whoever can do it. No call waits.
class Device {
  public:
    virtual ~Device() = default;
    virtual State state() const noexcept = 0;
    // Asks for a volume, and the device keeps it in its bounds. A newer job replaces an older one.
    virtual void set_volume(std::uint8_t percent, std::uint32_t job) noexcept = 0;
    // The latest job that has taken effect, zero for none.
    virtual std::uint32_t done() const noexcept = 0;
};

// The calls of the server, contracts/tools/base of the server repository. Every call gets one
// result. A read runs each time. A volume runs once for each ID, and one at a time: the same call
// again gets `pending` or the outcome from before, and another body under the ID is `invalid`.
//
// Nothing here waits. A job that has no outcome at its deadline is `unknown`, and a later end
// changes nothing. The ledger lives in memory and outlives a session, but no restart.
class Registry {
  public:
    static constexpr std::size_t entries = 64;
    static constexpr std::uint64_t retention_us = 900'000'000;
    static constexpr std::size_t waiting = 4; // Results that the writer has not taken.

    explicit Registry(Device &device) noexcept : device_(device) {}

    // What this build can do.
    static wire::Names names() noexcept { return {{"status", "volume"}, 2}; }

    // Pre: the wire codec has accepted the call. Beyond `waiting` results a call is ignored, and
    // the server sees it time out.
    void call(const wire::Call &asked, std::uint64_t received_us, std::uint64_t now_us) noexcept;
    void poll(std::uint64_t now_us) noexcept;
    // The session is over. Its results are dropped, and a job goes on to its outcome.
    void close() noexcept;

    // The oldest result, or null. It borrows this registry until the next call of `pop`.
    const wire::Result *front() noexcept;
    void pop() noexcept;

  private:
    struct Id {
        std::array<char, 64> text{};
        std::uint8_t size = 0;
        void operator=(wire::Text from) noexcept;
        wire::Text view() const noexcept { return {text.data(), size}; }
    };
    enum class Outcome : std::uint8_t { running, ok, failed, unknown };
    struct Entry {
        Id id; // Empty for a free one.
        std::uint8_t level{}, applied{};
        Outcome outcome{};
        std::uint32_t ttl_ms{};
        std::uint64_t settled_us{};
    };
    struct Reply {
        Id id;
        wire::Text status;
        std::array<char, 64> data{};
        std::size_t size = 0;
    };

    void volume(const wire::Call &asked, std::uint64_t received_us, std::uint64_t now_us) noexcept;
    template <typename Wanted> Entry *first(Wanted wanted) noexcept;
    Entry *find(wire::Text id) noexcept;
    Entry *vacant(std::uint64_t now_us) noexcept;
    void settle(Outcome outcome, std::uint64_t now_us) noexcept;
    void answer(const Entry &entry) noexcept;
    Reply &answer(wire::Text id, wire::Text status) noexcept;

    Device &device_;
    std::array<Entry, entries> ledger_{};
    Entry *running_ = nullptr;
    bool asked_ = false; // The present session waits for the running one.
    std::uint32_t job_ = 0;
    std::uint64_t deadline_us_ = 0;
    std::array<Reply, waiting> replies_{};
    std::size_t first_ = 0, count_ = 0;
    wire::Result result_;
};

} // namespace mikrobi::tools

#endif
