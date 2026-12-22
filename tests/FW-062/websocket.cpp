#include "websocket.hpp"

#include <array>

namespace mikrobi::test {
namespace {
std::uint32_t rotate(std::uint32_t word, unsigned bits) {
    return (word << bits) | (word >> (32U - bits));
}

std::array<std::uint32_t, 5> sha1(std::string text) {
    const std::uint64_t bits = text.size() * 8;
    text.push_back('\x80');
    while (text.size() % 64 != 56) {
        text.push_back('\0');
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        text.push_back(static_cast<char>(bits >> static_cast<unsigned>(shift)));
    }
    std::array<std::uint32_t, 5> h{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    for (std::size_t block = 0; block < text.size(); block += 64) {
        std::array<std::uint32_t, 80> w{};
        for (std::size_t i = 0; i < 64; ++i) {
            w[i / 4] = (w[i / 4] << 8U) | static_cast<unsigned char>(text[block + i]);
        }
        for (std::size_t i = 16; i < 80; ++i) {
            w[i] = rotate(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        auto v = h;
        for (std::size_t i = 0; i < 80; ++i) {
            std::uint32_t f = v[1] ^ v[2] ^ v[3];
            std::uint32_t k = i < 40 ? 0x6ed9eba1 : 0xca62c1d6;
            if (i < 20) {
                f = (v[1] & v[2]) | (~v[1] & v[3]);
                k = 0x5a827999;
            } else if (i >= 40 && i < 60) {
                f = (v[1] & v[2]) | (v[1] & v[3]) | (v[2] & v[3]);
                k = 0x8f1bbcdc;
            }
            const auto next = rotate(v[0], 5) + f + v[4] + k + w[i];
            v = {next, v[0], rotate(v[1], 30), v[2], v[3]};
        }
        for (std::size_t i = 0; i < 5; ++i) {
            h[i] += v[i];
        }
    }
    return h;
}

std::string accept_key(const std::string &key) {
    constexpr char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto hash = sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    std::string out;
    std::uint32_t bits = 0;
    unsigned held = 0;
    for (unsigned i = 0; i < 20; ++i) {
        bits = (bits << 8U) | ((hash[i / 4] >> (24U - 8U * (i % 4))) & 0xffU);
        held += 8;
        while (held >= 6) {
            held -= 6;
            out.push_back(digits[(bits >> held) & 63U]);
        }
    }
    out.push_back(digits[(bits << (6U - held)) & 63U]);
    return out + "=";
}
} // namespace

std::optional<std::string> WebSocketInput::upgrade() {
    const auto end = buffer.find("\r\n\r\n");
    if (end == std::string::npos) {
        return std::nullopt;
    }
    const std::string field = "Sec-WebSocket-Key: ";
    const auto at = buffer.find(field);
    const auto key =
        at == std::string::npos
            ? std::string{}
            : buffer.substr(at + field.size(), buffer.find("\r\n", at) - at - field.size());
    buffer.erase(0, end + 4);
    upgraded = true;
    return "HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n"
           "Sec-WebSocket-Protocol: mikrobi.v1\r\nSec-WebSocket-Accept: " +
           accept_key(key) + "\r\n\r\n";
}

std::optional<ClientFrame> WebSocketInput::next() {
    const auto byte = [this](std::size_t i) { return static_cast<unsigned char>(buffer[i]); };
    if (!upgraded || buffer.size() < 2) {
        return std::nullopt;
    }
    ClientFrame frame{byte(0) & 15U, (byte(1) & 128U) != 0, {}};
    std::size_t size = byte(1) & 127U, at = 2;
    if (size == 126) {
        if (buffer.size() < 4) {
            return std::nullopt;
        }
        size = byte(2) * 256U + byte(3);
        at = 4;
    }
    const std::size_t mask = at;
    at += frame.masked ? 4 : 0;
    if (buffer.size() < at + size) {
        return std::nullopt;
    }
    frame.payload = buffer.substr(at, size);
    for (std::size_t i = 0; frame.masked && i < size; ++i) {
        frame.payload[i] = static_cast<char>(frame.payload[i] ^ buffer[mask + i % 4]);
    }
    buffer.erase(0, at + size);
    return frame;
}

std::string server_frame(bool text, const std::string &payload) {
    std::string out(1, static_cast<char>(text ? 0x81 : 0x82));
    if (payload.size() < 126) {
        out.push_back(static_cast<char>(payload.size()));
    } else {
        out.push_back(126);
        out.push_back(static_cast<char>(payload.size() >> 8U));
        out.push_back(static_cast<char>(payload.size()));
    }
    return out + payload;
}

std::string control_frame(unsigned opcode, const std::string &payload) {
    return std::string{static_cast<char>(0x80U | opcode), static_cast<char>(payload.size())} +
           payload;
}

} // namespace mikrobi::test
