#include "tls_peer.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include <array>
#include <cerrno>
#include <random>

#include <doctest.h>

#include "tcp_socket.hpp"
#include "unique_fd.hpp"

namespace mikrobi::test {

namespace {

// Reproducible test keys. Never use such a generator outside a test.
int seeded_random(void *context, unsigned char *output, std::size_t size) {
    auto *random = static_cast<std::mt19937 *>(context);
    for (std::size_t index = 0; index < size; ++index) {
        output[index] = static_cast<unsigned char>((*random)());
    }
    return 0;
}

void generate_key(mbedtls_pk_context &key, std::mt19937 &random) {
    REQUIRE(mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) == 0);
    REQUIRE(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), seeded_random,
                                &random) == 0);
}

struct Subject {
    std::string name;
    std::string dns; // Empty for an authority.
    Validity validity;
    mbedtls_pk_context *key = nullptr;
    unsigned char serial = 0;
};

// Sign `subject` as the test authority and append it to the parsed chain.
void issue(const Subject &subject, mbedtls_pk_context &authority_key, std::mt19937 &random,
           mbedtls_x509_crt &output) {
    mbedtls_x509write_cert writer;
    mbedtls_x509write_crt_init(&writer);
    mbedtls_x509write_crt_set_version(&writer, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&writer, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&writer, subject.key);
    mbedtls_x509write_crt_set_issuer_key(&writer, &authority_key);
    auto serial = subject.serial;
    auto ok = mbedtls_x509write_crt_set_serial_raw(&writer, &serial, 1) == 0 &&
              mbedtls_x509write_crt_set_subject_name(&writer, subject.name.c_str()) == 0 &&
              mbedtls_x509write_crt_set_issuer_name(&writer, "CN=Synthetic Test CA") == 0 &&
              mbedtls_x509write_crt_set_validity(&writer, subject.validity.from.c_str(),
                                                 subject.validity.to.c_str()) == 0 &&
              mbedtls_x509write_crt_set_basic_constraints(&writer, subject.dns.empty(), -1) == 0;
    auto dns = subject.dns;
    mbedtls_x509_san_list names{};
    names.node.type = MBEDTLS_X509_SAN_DNS_NAME;
    names.node.san.unstructured_name.p = reinterpret_cast<unsigned char *>(dns.data());
    names.node.san.unstructured_name.len = dns.size();
    ok = ok &&
         (dns.empty() || mbedtls_x509write_crt_set_subject_alternative_name(&writer, &names) == 0);
    std::array<unsigned char, 1024> der{};
    const auto size =
        ok ? mbedtls_x509write_crt_der(&writer, der.data(), der.size(), seeded_random, &random) : 0;
    mbedtls_x509write_crt_free(&writer);
    REQUIRE(size > 0);
    // The writer fills the buffer from its end.
    const auto length = static_cast<std::size_t>(size);
    REQUIRE(mbedtls_x509_crt_parse_der(&output, der.data() + der.size() - length, length) == 0);
}

int send_bytes(void *fd, const unsigned char *data, std::size_t size) {
    const auto count = host::tcp_send(static_cast<host::UniqueFd *>(fd)->get(), data, size);
    return count >= 0                                ? static_cast<int>(count)
           : errno == EAGAIN || errno == EWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_WRITE
                                                     : MBEDTLS_ERR_SSL_CONN_EOF;
}

int receive_bytes(void *fd, unsigned char *data, std::size_t size) {
    const auto count = host::tcp_receive(static_cast<host::UniqueFd *>(fd)->get(), data, size);
    return count >= 0                                ? static_cast<int>(count)
           : errno == EAGAIN || errno == EWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_READ
                                                     : MBEDTLS_ERR_SSL_CONN_EOF;
}

bool waiting(int result) {
    return result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE;
}

} // namespace

struct TestPki::State {
    explicit State(std::uint32_t seed) : random(seed) {
        mbedtls_pk_init(&authority_key);
        mbedtls_pk_init(&server_key);
        mbedtls_x509_crt_init(&authority);
        mbedtls_x509_crt_init(&server);
    }
    ~State() {
        mbedtls_x509_crt_free(&server);
        mbedtls_x509_crt_free(&authority);
        mbedtls_pk_free(&server_key);
        mbedtls_pk_free(&authority_key);
    }
    State(const State &) = delete;
    State &operator=(const State &) = delete;

    std::mt19937 random;
    mbedtls_pk_context authority_key;
    mbedtls_pk_context server_key;
    mbedtls_x509_crt authority;
    mbedtls_x509_crt server;
};

TestPki::TestPki(std::uint32_t seed, const std::string &host, const Validity &server,
                 const Validity &authority)
    : state_(std::make_unique<State>(seed)) {
    auto &state = *state_;
    generate_key(state.authority_key, state.random);
    generate_key(state.server_key, state.random);
    issue({"CN=Synthetic Test CA", "", authority, &state.authority_key, 1}, state.authority_key,
          state.random, state.authority);
    issue({"CN=synthetic server", host, server, &state.server_key, 2}, state.authority_key,
          state.random, state.server);
}

TestPki::~TestPki() = default;

std::vector<std::uint8_t> TestPki::authority_der() const {
    const auto &raw = state_->authority.raw;
    return {raw.p, raw.p + raw.len};
}

struct TlsPeer::State {
    explicit State(std::mt19937 &random) {
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&config);
        REQUIRE(mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_SERVER,
                                            MBEDTLS_SSL_TRANSPORT_STREAM,
                                            MBEDTLS_SSL_PRESET_DEFAULT) == 0);
        mbedtls_ssl_conf_rng(&config, seeded_random, &random);
    }
    ~State() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&config);
    }
    State(const State &) = delete;
    State &operator=(const State &) = delete;

    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    host::UniqueFd listener;
    host::UniqueFd connection;
    std::uint16_t port = 0;
    int accepted = 0;
    bool established = false;
};

TlsPeer::TlsPeer(TestPki &pki) : state_(std::make_unique<State>(pki.state_->random)) {
    auto &state = *state_;
    REQUIRE(mbedtls_ssl_conf_own_cert(&state.config, &pki.state_->server,
                                      &pki.state_->server_key) == 0);
    REQUIRE(mbedtls_ssl_setup(&state.ssl, &state.config) == 0);
    mbedtls_ssl_set_bio(&state.ssl, &state.connection, send_bytes, receive_bytes, nullptr);

    state.listener = host::UniqueFd{::socket(AF_INET, SOCK_STREAM, 0)};
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    auto *generic = reinterpret_cast<sockaddr *>(&address);
    socklen_t size = sizeof(address);
    // A fixed window, inherited by connections, lets a test fill the path quickly and for good.
    const int window = 32'768;
    REQUIRE(::setsockopt(state.listener.get(), SOL_SOCKET, SO_RCVBUF, &window, sizeof(window)) ==
            0);
    REQUIRE(::bind(state.listener.get(), generic, size) == 0);
    REQUIRE(::listen(state.listener.get(), 4) == 0);
    REQUIRE(::getsockname(state.listener.get(), generic, &size) == 0);
    REQUIRE(::fcntl(state.listener.get(), F_SETFL, O_NONBLOCK) == 0);
    state.port = ntohs(address.sin_port);
}

TlsPeer::~TlsPeer() = default;
std::uint16_t TlsPeer::port() const noexcept { return state_->port; }
int TlsPeer::accepted() const noexcept { return state_->accepted; }
bool TlsPeer::established() const noexcept { return state_->established; }
void TlsPeer::step() {
    auto &state = *state_;
    if (host::UniqueFd next{::accept(state.listener.get(), nullptr, nullptr)}) {
        REQUIRE(::fcntl(next.get(), F_SETFL, O_NONBLOCK) == 0);
#ifdef SO_NOSIGPIPE
        const int enabled = 1;
        if (::setsockopt(next.get(), SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0) {
            REQUIRE(errno == EINVAL); // The client has reset this connection already.
            return;
        }
#endif
        state.connection = std::move(next);
        state.established = false;
        lost = false;
        ++state.accepted;
        REQUIRE(mbedtls_ssl_session_reset(&state.ssl) == 0);
    }
    if (!state.connection || silent || lost) {
        return;
    }
    if (!state.established) {
        const auto result = mbedtls_ssl_handshake(&state.ssl);
        state.established = result == 0;
        lost = result != 0 && !waiting(result);
        return;
    }
    if (!outgoing.empty()) {
        const auto *data = reinterpret_cast<const unsigned char *>(outgoing.data());
        const auto result = mbedtls_ssl_write(&state.ssl, data, outgoing.size());
        if (result > 0) {
            outgoing.erase(0, static_cast<std::size_t>(result));
        }
    }
    std::array<unsigned char, 8192> buffer{};
    while (reading && !lost) {
        const auto result = mbedtls_ssl_read(&state.ssl, buffer.data(), buffer.size());
        if (waiting(result)) {
            return;
        }
        lost = result <= 0;
        if (result > 0) {
            received.append(buffer.data(), buffer.data() + result);
        }
    }
}

void TlsPeer::hang_up() {
    REQUIRE(outgoing.empty());
    REQUIRE(mbedtls_ssl_close_notify(&state_->ssl) == 0);
    state_->connection.reset();
}

} // namespace mikrobi::test
