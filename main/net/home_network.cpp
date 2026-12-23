#include "home_network.hpp"

#include <esp_netif_sntp.h>
#include <sys/time.h>

#include "mikrobi/net/built_server.hpp"
#include "nvs_text.hpp"

namespace mikrobi::net {

namespace {

std::unique_ptr<host::TlsTrust> trust(const tls::Server *server, bool &trusted) {
    auto result =
        server == nullptr
            ? nullptr
            : host::TlsTrust::create({{server->anchor, server->anchor + server->anchor_bytes}});
    trusted = result != nullptr;
    return result;
}

std::vector<host::PeerAddress> peers(const tls::Server *server) {
    std::vector<host::PeerAddress> result;
    if (server != nullptr) {
        result.push_back({server->host, server->address});
    }
    return result;
}

// A function, because the compiler rejects the comparison of a known address with null.
bool missing(const tls::Server *server) { return server == nullptr; }

// Without a server no time is believable.
tls::TrustedClock believable(const hal::MonotonicClock &clock, const tls::Server *server) {
    return server == nullptr ? tls::TrustedClock(clock, {1}, {0})
                             : tls::TrustedClock(clock, server->earliest, server->latest);
}

} // namespace

HomeNetwork::HomeNetwork(const hal::MonotonicClock &clock, host::BufferPool &pool)
    : link_(driver_, clock, networks_), utc_(believable(clock, built_server)),
      tls_(trust(built_server, trusted_), peers(built_server), pool, clock, utc_) {}

Setup HomeNetwork::start() noexcept {
    if (missing(built_server)) {
        return Setup::no_server;
    }
    if (!trusted_) {
        return Setup::no_trust;
    }
    {
        NvsText settings(migrate::wifi_namespace);
        const auto status = settings.opened() == hal::Status::ok
                                ? migrate::read_wifi(settings, networks_).status
                                : settings.opened();
        if (status != hal::Status::ok) {
            return status == hal::Status::not_found ? Setup::no_wifi : Setup::no_settings;
        }
    } // NVS is closed before the radio starts.
    return driver_.start() && link_.start() ? Setup::ok : Setup::driver_failed;
}

void HomeNetwork::poll() noexcept {
    link_.poll();
    keep_time();
    tls_.poll();
}

std::uint32_t HomeNetwork::ready() const noexcept {
    hal::WallTime utc{};
    return utc_.read(utc) == hal::Status::ok ? link_.online() : 0;
}

// The SDK asks the time source from its own task, repeats a lost request, and sets the system
// clock. Only an answer is taken from there, never the system clock as such.
void HomeNetwork::keep_time() noexcept {
    if (!time_started_ && link_.online() != 0) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(built_server->time_source);
        time_started_ = esp_netif_sntp_init(&config) == ESP_OK;
    }
    if (time_started_ && esp_netif_sntp_sync_wait(0) == ESP_OK) { // True once per answer.
        timeval now{};
        gettimeofday(&now, nullptr);
        utc_.set({std::int64_t{now.tv_sec} * 1'000'000 + now.tv_usec});
    }
}

} // namespace mikrobi::net
