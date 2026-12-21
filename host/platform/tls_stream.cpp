#include "tls_stream.hpp"

#include <time.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include <algorithm>
#include <cerrno>

#include "mikrobi/contract/contract.hpp"
#include "tcp_socket.hpp"

#if defined(MBEDTLS_SSL_CLI_ALLOW_WEAK_CERTIFICATE_VERIFICATION_WITHOUT_HOSTNAME) ||               \
    defined(MBEDTLS_X509_TRUSTED_CERTIFICATE_CALLBACK) || defined(MBEDTLS_SSL_SESSION_TICKETS)
#error "This TLS profile would weaken certificate validation"
#endif

namespace mikrobi::host {

struct TlsTrust::State {
    State() {
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&random);
        mbedtls_x509_crt_init(&anchors);
        mbedtls_ssl_config_init(&config);
    }
    ~State() {
        mbedtls_ssl_config_free(&config);
        mbedtls_x509_crt_free(&anchors);
        mbedtls_ctr_drbg_free(&random);
        mbedtls_entropy_free(&entropy);
    }
    State(const State &) = delete;
    State &operator=(const State &) = delete;

    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context random;
    mbedtls_x509_crt anchors;
    mbedtls_ssl_config config;
};

struct TlsStream::State {
    State(UniqueFd connected, mbedtls_x509_time utc) : socket(std::move(connected)), now(utc) {
        mbedtls_ssl_init(&ssl);
    }
    ~State() { mbedtls_ssl_free(&ssl); }
    State(const State &) = delete;
    State &operator=(const State &) = delete;

    UniqueFd socket;
    mbedtls_x509_time now;
    mbedtls_ssl_context ssl;
    bool dates_checked = false;
    bool verified = false;
    bool write_in_flight = false;
};

namespace {

mbedtls_x509_time certificate_time(hal::WallTime utc) noexcept {
    constexpr std::int64_t second_us = 1'000'000;
    const auto seconds =
        static_cast<time_t>(utc.unix_us / second_us - (utc.unix_us % second_us < 0));
    tm parts{};
    const auto converted = ::gmtime_r(&seconds, &parts) != nullptr;
    MIKROBI_ENSURE(converted);
    static_cast<void>(converted);
    return {parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
            parts.tm_hour,        parts.tm_min,     parts.tm_sec};
}

int bio_result(long count, int want) noexcept {
    if (count >= 0) {
        return static_cast<int>(count);
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return want;
    }
    return errno == EPIPE || errno == ECONNRESET ? MBEDTLS_ERR_SSL_CONN_EOF
                                                 : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

int bio_send(void *socket, const unsigned char *data, std::size_t size) noexcept {
    return bio_result(tcp_send(static_cast<UniqueFd *>(socket)->get(), data, size),
                      MBEDTLS_ERR_SSL_WANT_WRITE);
}

int bio_receive(void *socket, unsigned char *data, std::size_t size) noexcept {
    return bio_result(tcp_receive(static_cast<UniqueFd *>(socket)->get(), data, size),
                      MBEDTLS_ERR_SSL_WANT_READ);
}

TlsProgress progress_of(int result) noexcept {
    switch (result) {
    case MBEDTLS_ERR_SSL_WANT_READ:
        return TlsProgress::want_read;
    case MBEDTLS_ERR_SSL_WANT_WRITE:
        return TlsProgress::want_write;
    case 0:
    case MBEDTLS_ERR_SSL_CONN_EOF:
    case MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY:
        return TlsProgress::closed;
    case MBEDTLS_ERR_X509_CERT_VERIFY_FAILED:
        return TlsProgress::untrusted;
    default:
        return TlsProgress::failed;
    }
}

TlsTransfer transfer_of(int result) noexcept {
    if (result > 0) {
        return {TlsProgress::done, static_cast<std::uint32_t>(result)};
    }
    return {progress_of(result), 0};
}

} // namespace

TlsTrust::TlsTrust() : state_(std::make_unique<State>()) {}
TlsTrust::~TlsTrust() = default;

std::unique_ptr<TlsTrust>
TlsTrust::create(const std::vector<std::vector<std::uint8_t>> &der_anchors) {
    std::unique_ptr<TlsTrust> trust(new TlsTrust);
    auto &state = *trust->state_;
    const auto parsed =
        std::all_of(der_anchors.begin(), der_anchors.end(), [&state](const auto &der) {
            return mbedtls_x509_crt_parse_der(&state.anchors, der.data(), der.size()) == 0;
        });
    if (der_anchors.empty() || !parsed ||
        mbedtls_ctr_drbg_seed(&state.random, mbedtls_entropy_func, &state.entropy, nullptr, 0) !=
            0 ||
        mbedtls_ssl_config_defaults(&state.config, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return nullptr;
    }
    mbedtls_ssl_conf_min_tls_version(&state.config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_authmode(&state.config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&state.config, &state.anchors, nullptr);
    mbedtls_ssl_conf_rng(&state.config, mbedtls_ctr_drbg_random, &state.random);
    return trust;
}

TlsStream::TlsStream() = default;
TlsStream::~TlsStream() = default;

std::unique_ptr<TlsStream> TlsStream::open(TlsTrust &trust, UniqueFd socket, const char *host,
                                           hal::WallTime now) {
    std::unique_ptr<TlsStream> stream(new TlsStream);
    stream->state_ = std::make_unique<State>(std::move(socket), certificate_time(now));
    auto &state = *stream->state_;
    if (mbedtls_ssl_setup(&state.ssl, &trust.state_->config) != 0 ||
        mbedtls_ssl_set_hostname(&state.ssl, host) != 0) {
        return nullptr;
    }
    // The library has no clock in this profile. Every certificate of the verified chain,
    // including the anchor, passes through this check with the injected time.
    const auto check_dates = [](void *context, mbedtls_x509_crt *certificate, int,
                                std::uint32_t *flags) {
        auto &self = *static_cast<State *>(context);
        self.dates_checked = true;
        if (mbedtls_x509_time_cmp(&certificate->valid_to, &self.now) < 0) {
            *flags |= MBEDTLS_X509_BADCERT_EXPIRED;
        }
        if (mbedtls_x509_time_cmp(&certificate->valid_from, &self.now) > 0) {
            *flags |= MBEDTLS_X509_BADCERT_FUTURE;
        }
        return 0;
    };
    mbedtls_ssl_set_verify(&state.ssl, check_dates, &state);
    mbedtls_ssl_set_bio(&state.ssl, &state.socket, bio_send, bio_receive, nullptr);
    return stream;
}

TlsProgress TlsStream::handshake() noexcept {
    auto &state = *state_;
    const auto result = mbedtls_ssl_handshake(&state.ssl);
    if (result != 0) {
        return progress_of(result);
    }
    state.verified = state.dates_checked && mbedtls_ssl_get_verify_result(&state.ssl) == 0;
    return state.verified ? TlsProgress::done : TlsProgress::untrusted;
}

TlsTransfer TlsStream::read(std::uint8_t *output, std::uint32_t capacity) noexcept {
    MIKROBI_REQUIRE(state_->verified);
    if (!state_->verified) {
        return {};
    }
    return transfer_of(mbedtls_ssl_read(&state_->ssl, output, capacity));
}

TlsTransfer TlsStream::write(const std::uint8_t *input, std::uint32_t size) noexcept {
    MIKROBI_REQUIRE(state_->verified && size > 0);
    if (!state_->verified) {
        return {};
    }
    const auto transfer = transfer_of(mbedtls_ssl_write(&state_->ssl, input, size));
    state_->write_in_flight = transfer.progress != TlsProgress::done;
    return transfer;
}

bool TlsStream::write_in_flight() const noexcept { return state_->write_in_flight; }
int TlsStream::socket() const noexcept { return state_->socket.get(); }

} // namespace mikrobi::host
