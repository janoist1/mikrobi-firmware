#ifndef MIKROBI_HOST_PLATFORM_TCP_SOCKET_HPP
#define MIKROBI_HOST_PLATFORM_TCP_SOCKET_HPP

#include <cstdint>
#include <string>

#include "unique_fd.hpp"

namespace mikrobi::host {

enum class TcpState : std::uint8_t { connected, pending, failed };

// Start a nonblocking connection to a numeric IPv4 or IPv6 address. Empty on failure.
// Closing the socket resets the connection, so unsent bytes never reach the peer later.
UniqueFd tcp_connect(const std::string &numeric_address, std::uint16_t port) noexcept;
TcpState tcp_connect_state(int fd) noexcept;

// Nonblocking transfers. Negative on failure with errno set. A broken peer raises no signal.
long tcp_send(int fd, const unsigned char *data, std::size_t size) noexcept;
long tcp_receive(int fd, unsigned char *data, std::size_t size) noexcept;

// Whether this errno of a transfer says that the connection is gone.
bool tcp_disconnected(int error) noexcept;

// Block until one of the poll(2) events is ready or the timeout passes.
bool tcp_wait(int fd, short events, int timeout_ms) noexcept;

} // namespace mikrobi::host

#endif
