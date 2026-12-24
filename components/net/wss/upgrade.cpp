#include "mikrobi/contract/contract.hpp"
#include "mikrobi/wss/client.hpp"

#include <algorithm>
#include <cstring>

namespace mikrobi::wss {
namespace {
using Word = std::uint32_t;
Word rotate(Word word, unsigned bits) { return (word << bits) | (word >> (32 - bits)); }

void compress(std::array<Word, 5> &state, const std::uint8_t *block) {
    std::array<Word, 80> w{};
    for (unsigned i = 0; i < 64; ++i) {
        w[i / 4] = (w[i / 4] << 8) | block[i];
    }
    for (unsigned i = 16; i < 80; ++i) {
        w[i] = rotate(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    auto [a, b, c, d, e] = state;
    for (unsigned i = 0; i < 80; ++i) {
        constexpr Word constants[] = {0x5a827999, 0x6ed9eba1, 0x8f1bbcdc, 0xca62c1d6};
        Word f = b ^ c ^ d;
        if (i < 20) {
            f = (b & c) | (~b & d);
        } else if (i >= 40 && i < 60) {
            f = (b & c) | (b & d) | (c & d);
        }
        Word next = rotate(a, 5) + f + e + constants[i / 20] + w[i];
        e = d;
        d = c;
        c = rotate(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

template <std::size_t N> auto base64(const std::array<std::uint8_t, N> &input) {
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::array<char, 4 * ((N + 2) / 3)> output{};
    std::size_t n = 0;
    for (std::size_t i = 0; i < N; i += 3) {
        const Word a = input[i];
        const Word b = i + 1 < N ? input[i + 1] : 0;
        const Word c = i + 2 < N ? input[i + 2] : 0;
        output[n++] = alphabet[a >> 2];
        output[n++] = alphabet[(a & 3) * 16 + (b >> 4)];
        output[n++] = i + 1 < N ? alphabet[(b & 15) * 4 + (c >> 6)] : '=';
        output[n++] = i + 2 < N ? alphabet[c & 63] : '=';
    }
    return output;
}

// RFC 6455 uses SHA-1 over exactly 60 ASCII bytes. The fixed padding
// spans two blocks, with a 480-bit length at the end of the second.
auto expected(const std::array<char, 24> &key) {
    std::array<std::uint8_t, 128> blocks{};
    std::memcpy(blocks.data(), key.data(), 24);
    std::memcpy(blocks.data() + 24, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", 36);
    blocks[60] = 0x80;
    blocks[126] = 1;
    blocks[127] = 0xe0;
    std::array<Word, 5> state{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    compress(state, blocks.data());
    compress(state, blocks.data() + 64);
    std::array<std::uint8_t, 20> digest{};
    for (unsigned i = 0; i < 20; ++i) {
        digest[i] = static_cast<std::uint8_t>(state[i / 4] >> (24 - 8 * (i % 4)));
    }
    return base64(digest);
}

bool alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
bool token(char c) { return alnum(c) || Bytes("!#$%&'*+-.^_`|~").find(c) != Bytes::npos; }
bool credential(Bytes s) {
    auto first = s.find('=');
    const auto body = s.substr(0, first);
    return !body.empty() && std::all_of(body.begin(), body.end(), [](char c) {
        return alnum(c) || Bytes("-._~+/").find(c) != Bytes::npos;
    }) && (first == Bytes::npos || s.find_first_not_of('=', first) == Bytes::npos);
}
std::size_t format(std::uint8_t *out, const hal::TlsEndpoint &ep, Bytes key, Bytes bearer) {
    const auto end = std::find(ep.host.begin(), ep.host.end(), '\0');
    if (!ep.port || end == ep.host.begin() || end == ep.host.end() ||
        !std::all_of(ep.host.begin(), end,
                     [](char c) { return alnum(c) || c == '.' || c == '-'; }) ||
        bearer.size() > send_capacity - 1024 || !credential(bearer)) {
        return 0;
    }
    std::size_t n = 0;
    auto append = [&](Bytes s) {
        MIKROBI_INVARIANT(n + s.size() <= send_capacity);
        std::memcpy(out + n, s.data(), s.size());
        n += s.size();
    };
    append("GET /mikrobi/v1/ HTTP/1.1\r\nHost: ");
    append(ep.host.data());
    if (ep.port != 443) {
        char port[5];
        auto start = sizeof(port);
        for (auto number = ep.port; number; number /= 10) {
            port[--start] = static_cast<char>('0' + number % 10);
        }
        append(":");
        append({port + start, sizeof(port) - start});
    }
    append("\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
           "Sec-WebSocket-Protocol: mikrobi.v1\r\nSec-WebSocket-Key: ");
    append(key);
    append("\r\nAuthorization: Bearer ");
    append(bearer);
    append("\r\n\r\n");
    return n;
}

Bytes trim(Bytes value) {
    auto start = value.find_first_not_of(" \t");
    if (start == Bytes::npos) {
        return {};
    }
    return value.substr(start, value.find_last_not_of(" \t") - start + 1);
}
bool equal(Bytes value, Bytes lower) {
    return value.size() == lower.size() &&
           std::equal(value.begin(), value.end(), lower.begin(),
                      [](char c, char l) { return (c >= 'A' && c <= 'Z' ? c + 32 : c) == l; });
}

struct Headers {
    Bytes accept, protocol;
    bool connection{}, websocket{};
    Time delay{};
    bool tokens(Bytes value, bool upgrade) {
        while (true) {
            auto comma = value.find(',');
            auto word = trim(value.substr(0, comma));
            if (word.empty() || !std::all_of(word.begin(), word.end(), token)) {
                return false;
            }
            if (upgrade) {
                websocket |= equal(word, "websocket");
            } else {
                connection |= equal(word, "upgrade");
            }
            if (comma == Bytes::npos) {
                return true;
            }
            value.remove_prefix(comma + 1);
        }
    }
    bool field(Bytes line) {
        auto colon = line.find(':');
        auto name = line.substr(0, colon);
        if (colon == Bytes::npos || name.empty() || !std::all_of(name.begin(), name.end(), token)) {
            return false;
        }
        auto value = trim(line.substr(colon + 1));
        if (equal(name, "connection")) {
            return tokens(value, false);
        }
        if (equal(name, "upgrade")) {
            return tokens(value, true);
        }
        if (equal(name, "sec-websocket-extensions")) {
            return false;
        }
        if (equal(name, "sec-websocket-protocol") || equal(name, "sec-websocket-accept")) {
            auto &target = equal(name, "sec-websocket-protocol") ? protocol : accept;
            if (!target.empty() || value.empty()) {
                return false;
            }
            target = value;
        }
        if (equal(name, "retry-after")) {
            // Publish only a complete delta in seconds, the longest if repeated.
            // Dates and malformed values leave the transient response on normal
            // jittered backoff.
            constexpr Time most = delay_limit / 1'000'000;
            Time seconds = 0;
            for (char c : value) {
                if (c < '0' || c > '9') {
                    return true;
                }
                seconds = std::min(most, seconds * 10 + static_cast<unsigned>(c - '0'));
            }
            delay = std::max(delay, seconds * 1'000'000);
        }
        return true;
    }
};

bool control(char c) {
    const auto byte = static_cast<unsigned char>(c); // Bytes above 127 are legal text.
    return byte < ' ' || byte == 127;
}

State parse(Bytes response, Bytes expected_accept, Time &delay, bool &refused) {
    auto end = response.find("\r\n");
    const auto status = response.substr(0, end);
    const auto version = status.substr(0, 9);
    if ((version != "HTTP/1.1 " && version != "HTTP/1.0 ") || status.size() < 12 ||
        (status.size() > 12 && status[12] != ' ') ||
        std::any_of(status.begin(), status.end(), control)) {
        return State::denied;
    }
    Headers fields;
    // An overlong response lacks its blank line. Judge only complete fields.
    bool valid = version == "HTTP/1.1 " && response.substr(response.size() - 4) == "\r\n\r\n";
    response = response.substr(0, response.rfind("\r\n") + 2);
    response.remove_prefix(std::min(response.size(), status.size() + 2));
    while (response.size() > 2) {
        end = response.find("\r\n");
        auto line = response.substr(0, end);
        const bool clean =
            std::none_of(line.begin(), line.end(), [](char c) { return control(c) && c != '\t'; });
        valid = clean && fields.field(line) && valid;
        response.remove_prefix(end + 2);
    }
    auto code = status.substr(9, 3);
    // Header faults deny an upgrade. A transient failure stays transient.
    if (code == "101" && valid && fields.websocket && fields.connection &&
        fields.protocol == "mikrobi.v1" && fields.accept == expected_accept) {
        return State::hello;
    }
    if (code == "429" || code == "408" ||
        (code.front() == '5' && code.find_first_not_of("0123456789") == Bytes::npos)) {
        delay = fields.delay;
        return State::waiting;
    }
    refused = code != "101"; // Otherwise it speaks another protocol than this client.
    return State::denied;
}
} // namespace

void Client::connected() noexcept {
    const auto &result = connection_.value;
    if (result.result.status != hal::Status::ok) {
        fail(result.result.status);
        return;
    }
    switch (result.resumption) {
    case hal::TlsResumption::full:
        ++counts_.full;
        break;
    case hal::TlsResumption::resumed:
        ++counts_.resumed;
        break;
    case hal::TlsResumption::unknown:
        ++counts_.unknown;
        break;
    }
    std::array<std::uint8_t, 16> nonce{};
    if (!session_.random(nonce.data(), nonce.size())) {
        retire(State::denied, clock_.now().us);
        return;
    }
    auto key = base64(nonce);
    accept_ = expected(key);
    unsent_ = format(tx_.data, endpoint_, {key.data(), key.size()}, session_.bearer());
    if (!unsent_) {
        retire(State::denied, clock_.now().us);
        return;
    }
    state_ = State::upgrading;
    phase_due_ = detail::plus(connection_.observed, 10'000'000);
    write_due_ = phase_due_;
}

void Client::upgrade() noexcept {
    Time delay{};
    const auto after = parse({response_.data(), response_size_}, {accept_.data(), accept_.size()},
                             delay, refused_);
    const Time now = clock_.now().us;
    if (after != State::hello) {
        retire(after, now, delay);
        return;
    }
    state_ = State::hello;
    phase_due_ = detail::plus(reading_.observed, 5'000'000);
    const auto offer = session_.hello();
    if (offer.empty() || offer.size() > text_limit) {
        retire(State::denied, now);
        return;
    }
    frame(Opcode::text, offer, phase_due_);
}
} // namespace mikrobi::wss
