#ifndef MIKROBI_LINK_LINK_HPP
#define MIKROBI_LINK_LINK_HPP

#include <array>
#include <cstddef>
#include <cstdint>

#include "mikrobi/hal/monotonic_clock.hpp"

namespace mikrobi::link {

// A saved Wi-Fi network. This is a secret: never log it, not even its name.
struct Network {
    std::array<char, 33> ssid{};     // 1 to 32 characters and a NUL.
    std::array<char, 65> password{}; // Up to 64 characters and a NUL. Empty for an open network.
};
struct Networks {
    std::array<Network, 10> items{};
    std::size_t size{};
};

// Why the last attempt or connection ended. Safe to report.
enum class Loss : std::uint8_t {
    none,
    not_found,  // No access point with this name in reach.
    refused,    // The access point did not accept us, for example for a wrong password.
    lost,       // The radio connection broke.
    no_address, // No IP address in time, or the address was withdrawn.
    driver,     // The driver failed or lost events.
};

// What the radio reports, in the order in which it happened.
struct Event {
    enum class Kind : std::uint8_t {
        associated,   // The access point accepted us. The address follows.
        address,      // The station can send and receive.
        address_lost, // The address is gone, the radio connection may still be up.
        down,         // The attempt or the connection ended by itself.
        stopped,      // A restart stopped the radio. Nothing from before it follows.
        overrun,      // Events were dropped, so the state is unknown.
    };
    Kind kind{};
    Loss loss{}; // For down.
};

// The radio. It never reconnects by itself, and its events do not say to which attempt they
// belong. All calls come from the owner of the link.
class Driver {
  public:
    virtual ~Driver() = default;
    // Copies the network and starts an attempt. After true it ends with one down event, unless
    // the radio restarts first. After false its state is unknown.
    virtual bool connect(const Network &network) noexcept = 0;
    // Ends whatever goes on by stopping and starting the radio. Blocks for that. The stopped event
    // follows if it worked.
    virtual void restart() noexcept = 0;
    // The oldest event that was not read yet, or false.
    virtual bool next(Event &event) noexcept = 0;
    virtual std::uint32_t entropy() noexcept = 0;
};

enum class State : std::uint8_t { off, waiting, joining, online, leaving };

// The one owner of Wi-Fi reconnects. It tries the saved networks in order, waits after each full
// round, and returns first to the network that was lost.
//
// A new attempt starts only when the radio is known to be idle: after the down event of the old
// one, or after the stopped event of a restart. Without that event the radio restarts again after
// the leave limit. So no event can belong to an older attempt, except an address that overtook its
// down event. That is why an address counts only after the association of the same attempt.
//
// The socket client keeps its own backoff, so it may run only while online() is not zero: start it
// when a new number appears, stop it when the number goes. Sockets do not notice a lost radio.
// tls::TimeKeeper adds the trusted time to this rule.
class Link {
  public:
    // The waits between rounds double from the first to the last, less up to one half at random.
    // A connection has to hold for `stable_us` to start again from the first.
    static constexpr std::uint64_t first_wait_us = 1'000'000, last_wait_us = 30'000'000;
    static constexpr std::uint64_t stable_us = 5'000'000;
    static constexpr std::uint64_t join_limit_us = 20'000'000;
    static constexpr std::uint64_t leave_limit_us = 3'000'000;

    // Everything is borrowed. The networks must not change while the link runs.
    Link(Driver &driver, const hal::MonotonicClock &clock, const Networks &networks) noexcept
        : driver_(driver), clock_(clock), networks_(networks) {}
    Link(const Link &) = delete;
    Link &operator=(const Link &) = delete;

    // False without a saved network. Safe to repeat, also while the last connection still ends.
    bool start() noexcept;
    // Ends in off once the radio has stopped. Poll until then.
    void stop() noexcept;
    void poll() noexcept;

    State state() const noexcept { return state_; }
    // Names this connection while there is an address, zero otherwise. Every connection differs.
    std::uint32_t online() const noexcept { return state_ == State::online ? attempt_ : 0; }
    Loss last_loss() const noexcept { return loss_; }
    // When poll has work without an event, UINT64_MAX for never.
    std::uint64_t next_due() const noexcept { return due_; }

  private:
    void handle(const Event &event) noexcept;
    void join() noexcept;
    void leave(Loss loss) noexcept;
    void restart() noexcept;
    void ended() noexcept;
    std::uint64_t wait() noexcept;

    Driver &driver_;
    const hal::MonotonicClock &clock_;
    const Networks &networks_;
    State state_ = State::off;
    Loss loss_ = Loss::none;
    bool wanted_ = false;
    bool associated_ = false; // This attempt reached its access point.
    bool connected_ = false;  // This attempt had an address.
    std::uint32_t attempt_ = 0;
    std::size_t index_ = 0;  // The network to try next, or in use.
    std::size_t failed_ = 0; // Networks that failed in this round.
    std::uint64_t online_since_us_ = 0;
    std::uint64_t window_us_ = first_wait_us;
    std::uint64_t due_ = UINT64_MAX;
};

} // namespace mikrobi::link

#endif
