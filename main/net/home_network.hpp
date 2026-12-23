#ifndef MIKROBI_NET_HOME_NETWORK_HPP
#define MIKROBI_NET_HOME_NETWORK_HPP

#include <optional>

#include "mikrobi/link/link.hpp"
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

// Wi-Fi, trusted time and TLS of the robot, for one owner task. Keep it in internal RAM and for the
// whole life of the program. FW-067 owns the task, the buffers and the monotonic clock.
class HomeNetwork {
  public:
    HomeNetwork(const hal::MonotonicClock &clock, host::BufferPool &pool);

    // Once, before anything else opens NVS. Blocks for the start of the radio.
    Setup start() noexcept;
    // Never waits for the peer, but a TLS handshake computes for a while inside it.
    void poll() noexcept;

    // Not zero while there is an address and trusted time. A new number is a new connection:
    // start the socket client then, and stop it as soon as the number changes.
    std::uint32_t ready() const noexcept;
    hal::Network &port() noexcept { return tls_; }
    const link::Link &wifi() const noexcept { return link_; }

  private:
    void keep_time() noexcept;

    bool trusted_ = false;
    bool time_started_ = false;
    link::Networks networks_{};
    WifiDriver driver_;
    link::Link link_;
    tls::TrustedClock utc_;
    host::TlsNetwork tls_;
};

} // namespace mikrobi::net

#endif
