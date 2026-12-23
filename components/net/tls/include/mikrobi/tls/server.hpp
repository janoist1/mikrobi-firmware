#ifndef MIKROBI_TLS_SERVER_HPP
#define MIKROBI_TLS_SERVER_HPP

#include <cstddef>
#include <cstdint>

#include "mikrobi/hal/wall_clock.hpp"

namespace mikrobi::tls {

// What one build trusts and where it connects. tools/build/server.py checks and generates it from
// a file outside this repository. The values are private: report that they exist, never what
// they are. Text is NUL-terminated, and everything lives as long as the program.
struct Server {
    const char *host;    // The name that the certificate has to carry.
    const char *address; // Numeric. There is no name lookup.
    std::uint16_t port;
    const char *time_source; // The SNTP server, a name or an address.
    // The bounds of a believable clock, see TrustedClock.
    hal::WallTime earliest;
    hal::WallTime latest;
    const std::uint8_t *anchor; // The only trusted certificate authority, DER.
    std::size_t anchor_bytes;
    const char *bearer; // The token of this robot, or null. It never goes into a log.
};

} // namespace mikrobi::tls

#endif
