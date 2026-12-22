#ifndef MIKROBI_TESTS_FW062_WEBSOCKET_HPP
#define MIKROBI_TESTS_FW062_WEBSOCKET_HPP

#include <cstdint>
#include <optional>
#include <string>

namespace mikrobi::test {

// The server side of RFC 6455, written without any FW-017 code so that both ends stay independent.
struct ClientFrame {
    unsigned opcode{};
    bool masked{};
    std::string payload;
};

struct WebSocketInput {
    std::string buffer;
    bool upgraded = false;
    // The 101 response once the whole request has arrived.
    std::optional<std::string> upgrade();
    std::optional<ClientFrame> next();
};

std::string server_frame(bool text, const std::string &payload);
std::string control_frame(unsigned opcode, const std::string &payload);

} // namespace mikrobi::test

#endif
