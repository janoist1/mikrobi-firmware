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

struct Event {
    enum class Kind : std::uint8_t {
        address,      // The station can send and receive.
        address_lost, // The address is gone, the radio connection may still be up.
        down,         // The attempt is over. Nothing of it follows.
        overrun,      // Events were dropped, so the state is unknown.
    };
    Kind kind{};
    std::uint32_t attempt{};
    Loss loss{}; // For down.
};

// The radio. It never reconnects by itself. All calls come from the owner of the link, and none
// of them waits for the radio.
class Driver {
  public:
    virtual ~Driver() = default;
    // Copies the network and starts the only attempt. After true, one down event ends it,
    // whatever happens. After false there is no attempt and no event.
    virtual bool connect(const Network &network, std::uint32_t attempt) noexcept = 0;
    // Ends the attempt or the connection. The down event follows later.
    virtual void disconnect() noexcept = 0;
    // The oldest event that was not read yet, or false.
    virtual bool next(Event &event) noexcept = 0;
    virtual std::uint32_t entropy() noexcept = 0;
};

enum class State : std::uint8_t { off, waiting, joining, online, leaving };

// The one owner of Wi-Fi reconnects. It tries the saved networks in order, waits after each full
// round, and returns first to the network that was lost. A new attempt starts only after the old
// one has ended, and events of any other attempt are ignored.
//
// The socket client keeps its own backoff, so it may run only while online() is not zero: start it
// when a new number appears, stop it when the number goes. Sockets do not notice a lost radio.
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
    // Ends in off once the driver has let go. Poll until then.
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
    void ended() noexcept;
    std::uint64_t wait() noexcept;

    Driver &driver_;
    const hal::MonotonicClock &clock_;
    const Networks &networks_;
    State state_ = State::off;
    Loss loss_ = Loss::none;
    bool wanted_ = false;
    bool connected_ = false; // This attempt had an address.
    std::uint32_t attempt_ = 0;
    std::size_t index_ = 0;  // The network to try next, or in use.
    std::size_t failed_ = 0; // Networks that failed in this round.
    std::uint64_t online_since_us_ = 0;
    std::uint64_t window_us_ = first_wait_us;
    std::uint64_t due_ = UINT64_MAX;
};

} // namespace mikrobi::link

#endif
