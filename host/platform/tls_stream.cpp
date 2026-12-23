#include "tls_stream.hpp"

#include <time.h>

#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
// The T25S compiles this file against Mbed TLS 4, where TLS takes its random numbers from PSA.
#if MBEDTLS_VERSION_MAJOR >= 4
#include <psa/crypto.h>
#else
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#endif

#include <algorithm>
#include <cerrno>
#include <new>

#include "mikrobi/contract/contract.hpp"
#include "tcp_socket.hpp"

#if defined(MBEDTLS_SSL_CLI_ALLOW_WEAK_CERTIFICATE_VERIFICATION_WITHOUT_HOSTNAME) ||               \
    defined(MBEDTLS_X509_TRUSTED_CERTIFICATE_CALLBACK) || defined(MBEDTLS_SSL_SESSION_TICKETS)
#error "This TLS profile would weaken certificate validation"
#endif

namespace mikrobi::host {

// The random generator of one trust object.
#if MBEDTLS_VERSION_MAJOR >= 4
struct TlsRandom {
    static bool start(mbedtls_ssl_config &) noexcept { return psa_crypto_init() == PSA_SUCCESS; }
};
#else
struct TlsRandom {
    TlsRandom() {
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&random);
    }
    ~TlsRandom() {
        mbedtls_ctr_drbg_free(&random);
        mbedtls_entropy_free(&entropy);
    }
    TlsRandom(const TlsRandom &) = delete;
    TlsRandom &operator=(const TlsRandom &) = delete;

    bool start(mbedtls_ssl_config &config) noexcept {
        mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &random);
        return mbedtls_ctr_drbg_seed(&random, mbedtls_entropy_func, &entropy, nullptr, 0) == 0;
    }

    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context random;
};
#endif

struct TlsTrust::State {
    State() {
        mbedtls_x509_crt_init(&anchors);
        mbedtls_ssl_config_init(&config);
    }
    ~State() {
        mbedtls_ssl_config_free(&config);
        mbedtls_x509_crt_free(&anchors);
    }
    State(const State &) = delete;
    State &operator=(const State &) = delete;

    TlsRandom random;
    mbedtls_x509_crt anchors;
    mbedtls_ssl_config config;
};

struct TlsStream::State {
    State(UniqueFd connected, const hal::WallClock &utc)
        : socket(std::move(connected)), clock(utc) {
        mbedtls_ssl_init(&ssl);
    }
    ~State() { mbedtls_ssl_free(&ssl); }
    State(const State &) = delete;
    State &operator=(const State &) = delete;

    void add_certificate(const mbedtls_x509_crt &certificate) noexcept;
    std::uint32_t check_dates() noexcept;

    UniqueFd socket;
    const hal::WallClock &clock;
    mbedtls_ssl_context ssl;
    // The time in which every certificate of the verified chain is valid.
    mbedtls_x509_time valid_from{};
    mbedtls_x509_time valid_to{};
    bool chain_seen = false;
    bool clock_unknown = false;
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

void TlsStream::State::add_certificate(const mbedtls_x509_crt &certificate) noexcept {
    if (!chain_seen || mbedtls_x509_time_cmp(&certificate.valid_from, &valid_from) > 0) {
        valid_from = certificate.valid_from;
    }
    if (!chain_seen || mbedtls_x509_time_cmp(&certificate.valid_to, &valid_to) < 0) {
        valid_to = certificate.valid_to;
    }
    chain_seen = true;
}

// Zero if the chain is valid at this moment. Fails without a chain or without the time.
std::uint32_t TlsStream::State::check_dates() noexcept {
    hal::WallTime utc{};
    clock_unknown = clock.read(utc) != hal::Status::ok;
    if (clock_unknown || !chain_seen) {
        return MBEDTLS_X509_BADCERT_OTHER;
    }
    const auto now = certificate_time(utc);
    std::uint32_t flags = 0;
    if (mbedtls_x509_time_cmp(&valid_to, &now) < 0) {
        flags |= MBEDTLS_X509_BADCERT_EXPIRED;
    }
    if (mbedtls_x509_time_cmp(&valid_from, &now) > 0) {
        flags |= MBEDTLS_X509_BADCERT_FUTURE;
    }
    return flags;
}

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
        mbedtls_ssl_config_defaults(&state.config, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0 ||
        !state.random.start(state.config)) {
        return nullptr;
    }
    mbedtls_ssl_conf_min_tls_version(&state.config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_authmode(&state.config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&state.config, &state.anchors, nullptr);
    return trust;
}

TlsStream::TlsStream() = default;
TlsStream::~TlsStream() = default;

std::unique_ptr<TlsStream> TlsStream::open(TlsTrust &trust, UniqueFd socket, const char *host,
                                           const hal::WallClock &clock) {
    // The port has to report the lack of memory instead of throwing out of poll.
    std::unique_ptr<TlsStream> stream(new (std::nothrow) TlsStream);
    if (!stream) {
        return nullptr;
    }
    stream->state_.reset(new (std::nothrow) State(std::move(socket), clock));
    if (!stream->state_) {
        return nullptr;
    }
    auto &state = *stream->state_;
    if (mbedtls_ssl_setup(&state.ssl, &trust.state_->config) != 0 ||
        mbedtls_ssl_set_hostname(&state.ssl, host) != 0) {
        return nullptr;
    }
    // The library has no clock in this profile. Every certificate of the verified chain,
    // including the anchor, passes through this check.
    const auto verify = [](void *context, mbedtls_x509_crt *certificate, int,
                           std::uint32_t *flags) {
        auto &self = *static_cast<State *>(context);
        self.add_certificate(*certificate);
        *flags |= self.check_dates();
        return 0;
    };
    mbedtls_ssl_set_verify(&state.ssl, verify, &state);
    mbedtls_ssl_set_bio(&state.ssl, &state.socket, bio_send, bio_receive, nullptr);
    return stream;
}

TlsProgress TlsStream::handshake() noexcept {
    auto &state = *state_;
    const auto result = mbedtls_ssl_handshake(&state.ssl);
    if (result != 0) {
        const auto progress = progress_of(result);
        return progress == TlsProgress::untrusted && state.clock_unknown
                   ? TlsProgress::clock_unknown
                   : progress;
    }
    // The peer can delay its last message past the verification, so check the dates again.
    state.verified = mbedtls_ssl_get_verify_result(&state.ssl) == 0 && state.check_dates() == 0;
    if (state.verified) {
        return TlsProgress::done;
    }
    return state.clock_unknown ? TlsProgress::clock_unknown : TlsProgress::untrusted;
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
