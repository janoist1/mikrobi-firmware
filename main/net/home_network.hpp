#ifndef MIKROBI_NET_HOME_NETWORK_HPP
#define MIKROBI_NET_HOME_NETWORK_HPP

#include <optional>

#include "mikrobi/link/link.hpp"
#include "mikrobi/tls/server.hpp"
#include "mikrobi/tls/time_keeper.hpp"
#include "mikrobi/tls/trusted_clock.hpp"
#include "tls_network.hpp"
#include "wifi_driver.hpp"

namespace mikrobi::net {

// Why the network cannot start. Each needs a person, so there is no retry.
enum class Setup : std::uint8_t {
    ok,
    no_server,   // Built without the private server file.
    no_trust,    // The certificate authority of the build does not parse.
    no_settings, // The old settings could not be opened or read. They were not touched.
    no_wifi,     // The old settings hold no usable network.
    driver_failed,
};

// SNTP of the SDK. It asks from its own task and sets the system clock. Only an answer is taken
// from there, never the system clock as such.
class SntpSource final : public tls::TimeSource {
  public:
    explicit SntpSource(const char *server) noexcept : server_(server) {}
    bool ask() noexcept override;
    bool answer(hal::WallTime &utc) noexcept override;

  private:
    const char *server_;
    bool started_ = false;
};

// Wi-Fi, trusted time and TLS of the robot, for one owner task. Keep it in internal RAM and for the
// whole life of the program. FW-067 owns the task, the buffers and the monotonic clock.
class HomeNetwork {
  public:
    // Everything is borrowed. The server is null in a build without one.
    HomeNetwork(const hal::MonotonicClock &clock, host::BufferPool &pool,
                const tls::Server *server);

    // Once, before anything else opens NVS. Blocks for the start of the radio.
    Setup start() noexcept;
    // Never waits for the peer, but a TLS handshake computes for a while inside it.
    void poll() noexcept;

    // Not zero while there is an address and trusted time. FW-067 has to stop the socket client as
    // soon as the number changes and start it with the new one. Without the stop a client that was
    // denied under a wrong time stays denied.
    std::uint32_t ready() const noexcept { return time_.ready(); }
    // The server's certificate was refused. Once per refusal.
    void doubt_time() noexcept { time_.doubt(); }
    // Leaves the Wi-Fi. A radio that no longer answers never gets there, so wait with a limit.
    void stop() noexcept { link_.stop(); }
    bool off() const noexcept { return link_.state() == link::State::off; }
    hal::Network &port() noexcept { return tls_; }
    const link::Link &wifi() const noexcept { return link_; }

  private:
    const tls::Server *server_;
    bool trusted_ = false;
    link::Networks networks_{};
    WifiDriver driver_;
    link::Link link_;
    tls::TrustedClock utc_;
    SntpSource sntp_;
    tls::TimeKeeper time_;
    host::TlsNetwork tls_;
};

} // namespace mikrobi::net

#endif
