#include "tcp_socket.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/poll.h> // The SDK of the T25S has no <poll.h>.
#include <sys/socket.h>

#include <cerrno>

namespace mikrobi::host {

namespace {

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0; // macOS uses SO_NOSIGPIPE instead.
#endif

template <typename Value> bool set_option(int fd, int level, int name, const Value &value) {
    return ::setsockopt(fd, level, name, &value, sizeof(value)) == 0;
}

bool configure(int fd) noexcept {
    const auto flags = ::fcntl(fd, F_GETFL);
    const linger reset_on_close{1, 0};
    auto ok = flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 &&
              set_option(fd, IPPROTO_TCP, TCP_NODELAY, 1) &&
              set_option(fd, SOL_SOCKET, SO_LINGER, reset_on_close);
#ifndef ESP_PLATFORM // Its sockets know neither processes nor this flag.
    ok = ok && ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
#endif
#ifdef SO_NOSIGPIPE
    ok = ok && set_option(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
    return ok;
}

template <typename Address> UniqueFd start(int family, const Address &address) noexcept {
    UniqueFd fd(::socket(family, SOCK_STREAM, 0));
    if (!fd || !configure(fd.get())) {
        return UniqueFd{};
    }
    // The sockets API takes every address family through the generic header type.
    const auto *generic = reinterpret_cast<const sockaddr *>(&address);
    if (::connect(fd.get(), generic, sizeof(address)) != 0 && errno != EINPROGRESS) {
        return UniqueFd{};
    }
    return fd;
}

} // namespace

UniqueFd tcp_connect(const std::string &numeric_address, std::uint16_t port) noexcept {
    sockaddr_in v4{};
    v4.sin_family = AF_INET;
    v4.sin_port = htons(port);
    if (::inet_pton(AF_INET, numeric_address.c_str(), &v4.sin_addr) == 1) {
        return start(AF_INET, v4);
    }
    sockaddr_in6 v6{};
    v6.sin6_family = AF_INET6;
    v6.sin6_port = htons(port);
    if (::inet_pton(AF_INET6, numeric_address.c_str(), &v6.sin6_addr) == 1) {
        return start(AF_INET6, v6);
    }
    return UniqueFd{};
}

TcpState tcp_connect_state(int fd) noexcept {
    if (!tcp_wait(fd, POLLOUT, 0)) {
        return TcpState::pending;
    }
    int error = 0;
    socklen_t size = sizeof(error);
    const auto known = ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == 0;
    return known && error == 0 ? TcpState::connected : TcpState::failed;
}

long tcp_send(int fd, const unsigned char *data, std::size_t size) noexcept {
    return ::send(fd, data, size, kSendFlags);
}

long tcp_receive(int fd, unsigned char *data, std::size_t size) noexcept {
    return ::recv(fd, data, size, 0);
}

// lwIP reports most lost connections with the last two.
bool tcp_disconnected(int error) noexcept {
    return error == EPIPE || error == ECONNRESET || error == ECONNABORTED || error == ENOTCONN;
}

bool tcp_wait(int fd, short events, int timeout_ms) noexcept {
    pollfd item{fd, events, 0};
    return ::poll(&item, 1, timeout_ms) > 0;
}

} // namespace mikrobi::host
