#include "home_network.hpp"

#include <esp_netif_sntp.h>
#include <sys/time.h>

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

// Without a server no time is believable.
tls::TrustedClock believable(const hal::MonotonicClock &clock, const tls::Server *server) {
    return server == nullptr ? tls::TrustedClock(clock, {1}, {0})
                             : tls::TrustedClock(clock, server->earliest, server->latest);
}

} // namespace

HomeNetwork::HomeNetwork(const hal::MonotonicClock &clock, host::BufferPool &pool,
                         const tls::Server *server)
    : server_(server), link_(driver_, clock, networks_), utc_(believable(clock, server)),
      sntp_(server == nullptr ? "" : server->time_source), time_(sntp_, clock, utc_),
      tls_(trust(server, trusted_), peers(server), pool, clock, utc_) {}

Setup HomeNetwork::start() noexcept {
    if (server_ == nullptr) {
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
    time_.poll(link_.online());
    tls_.poll();
}

bool SntpSource::ask() noexcept {
    if (started_) {
        return esp_netif_sntp_start() == ESP_OK; // Drops the running request and sends a new one.
    }
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(server_);
    started_ = esp_netif_sntp_init(&config) == ESP_OK;
    return started_;
}

bool SntpSource::answer(hal::WallTime &utc) noexcept {
    if (!started_ || esp_netif_sntp_sync_wait(0) != ESP_OK) {
        return false;
    }
    timeval now{};
    gettimeofday(&now, nullptr);
    utc.unix_us = std::int64_t{now.tv_sec} * 1'000'000 + now.tv_usec;
    return true;
}

} // namespace mikrobi::net
