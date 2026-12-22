#include "json.hpp"
#include "mikrobi/contract/contract.hpp"

#include <algorithm>
#include <cstring>

namespace mikrobi::wire::json {
namespace {
bool space(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool utf8(Text s) {
    unsigned remaining = 0, low = 128, high = 191;
    for (char c : s) {
        const auto b = static_cast<unsigned char>(c);
        if (remaining) {
            if (b < low || b > high) {
                return false;
            }
            --remaining;
            low = 128;
            high = 191;
        } else if (b >= 128) {
            if (b < 194 || b > 244) {
                return false;
            }
            remaining = b < 224 ? 1U : b < 240 ? 2U : 3U;
            if (b == 224) {
                low = 160;
            }
            if (b == 237) {
                high = 159;
            }
            if (b == 240) {
                low = 144;
            }
            if (b == 244) {
                high = 143;
            }
        }
    }
    return remaining == 0;
}

// Overflow rounds to infinity at 2^1024 - 2^970. Compare decimal digits
// directly, independent of locale, libc allocation and floating point mode.
bool finite(Text mantissa, int exponent) {
    constexpr Text limit = "17976931348623158079372897140530341507993413271003782693617377898044496"
                           "8292764750946649017977587207096330286"
                           "41669288791094655554785194040263065748867150582068190890200070838367627"
                           "3854845817711531764475730270069855571"
                           "36695962284291481986083493647529271907416844436551070434271155969950809"
                           "3042880177904174497792";
    std::size_t significant = 0;
    bool fraction = false;
    int order = 0;
    for (char c : mantissa) {
        if (c == '.') {
            fraction = true;
            continue;
        }
        if (fraction) {
            --exponent;
        }
        if (!significant && c == '0') {
            continue;
        }
        if (!order && significant < limit.size()) {
            order = c - limit[significant];
        }
        ++significant;
    }
    if (!significant) {
        return true;
    }
    exponent += static_cast<int>(significant);
    return exponent < 309 ||
           (exponent == 309 && (order < 0 || (!order && significant < limit.size())));
}
Text decoded(const char *p) {
    std::uint16_t length{};
    std::memcpy(&length, p, 2);
    return {p + 2, length};
}
struct Parser {
    Text input;
    char *strings{};
    std::uint16_t *keys{};
    std::size_t pos{}, used{};
    Status error = Status::invalid_control;
    char peek() const { return pos < input.size() ? input[pos] : '\0'; }
    bool eat(char c) {
        if (peek() != c) {
            return false;
        }
        ++pos;
        return true;
    }
    void white() {
        while (space(peek())) {
            ++pos;
        }
    }
    bool large() {
        error = Status::too_large;
        return false;
    }
    bool number() {
        eat('-');
        const auto start = pos;
        if (!eat('0')) {
            if (!digit(peek())) {
                return false;
            }
            while (digit(peek())) {
                ++pos;
            }
        }
        if (eat('.')) {
            if (!digit(peek())) {
                return false;
            }
            while (digit(peek())) {
                ++pos;
            }
        }
        const Text mantissa = input.substr(start, pos - start);
        int exponent = 0;
        if (eat('e') || eat('E')) {
            bool negative = eat('-');
            if (!negative) {
                eat('+');
            }
            if (!digit(peek())) {
                return false;
            }
            while (digit(peek())) {
                exponent = std::min(20000, exponent * 10 + (input[pos++] - '0'));
            }
            if (negative) {
                exponent = -exponent;
            }
        }
        return finite(mantissa, exponent);
    }
    bool hex(Count &v) {
        v = 0;
        for (int i = 0; i < 4; i++) {
            const char c = peek();
            v *= 16;
            if (digit(c)) {
                v += static_cast<Count>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v += static_cast<Count>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v += static_cast<Count>(c - 'A' + 10);
            } else {
                return false;
            }
            ++pos;
        }
        return true;
    }
    bool escape(char *&out) {
        if (!eat('u')) {
            constexpr Text simple = "\"\\/bfnrt";
            auto index = simple.find(peek());
            if (index == Text::npos) {
                return false;
            }
            *out++ = "\"\\/\b\f\n\r\t"[index];
            ++pos;
            return true;
        }
        Count cp{};
        if (!hex(cp)) {
            return false;
        }
        if (cp >= 0xd800 && cp <= 0xdfff) {
            Count low{};
            if (cp >= 0xdc00 || !eat('\\') || !eat('u') || !hex(low) || low < 0xdc00 ||
                low > 0xdfff) {
                return false;
            }
            cp = 65536 + (cp - 0xd800) * 1024 + low - 0xdc00;
        }
        if (cp < 128) {
            *out++ = static_cast<char>(cp);
            return true;
        }
        unsigned shift = cp < 2048 ? 6U : cp < 65536 ? 12U : 18U;
        const unsigned lead = shift == 6 ? 192U : shift == 12 ? 224U : 240U;
        *out++ = static_cast<char>(lead | (cp >> shift));
        while (shift) {
            shift -= 6;
            *out++ = static_cast<char>(128U | ((cp >> shift) & 63U));
        }
        return true;
    }
    bool string() {
        const auto start = pos;
        if (!eat('"') || pos == input.size()) {
            return false;
        }
        char *out = strings + start + 2;
        while (!eat('"')) {
            if (pos + 1 >= input.size() || static_cast<unsigned char>(peek()) < 32) {
                return false;
            }
            if (eat('\\')) {
                if (!escape(out)) {
                    return false;
                }
            } else {
                *out++ = input[pos++];
            }
        }
        const auto length = static_cast<std::uint16_t>(out - (strings + start + 2));
        if (length > 2048) {
            return large();
        }
        std::memcpy(strings + start, &length, 2);
        return true;
    }
    bool member(std::size_t first) {
        const auto key = pos;
        if (!string()) {
            return false;
        }
        const Text name = decoded(strings + key);
        for (auto i = first; i < used; ++i) {
            if (decoded(strings + keys[i]) == name) {
                return false;
            }
        }
        if (used == text_limit / 5) {
            return false;
        }
        keys[used++] = static_cast<std::uint16_t>(key);
        white();
        return eat(':');
    }
    bool value(unsigned depth) {
        white();
        if (peek() == '"') {
            return string();
        }
        for (Text literal : {"true", "false", "null"}) {
            if (input.substr(pos, literal.size()) == literal) {
                pos += literal.size();
                return true;
            }
        }
        const bool object = eat('{');
        if (!object && !eat('[')) {
            return number();
        }
        if (depth >= 8) {
            return large();
        }
        const auto first = used;
        const char end = object ? '}' : ']';
        white();
        if (eat(end)) {
            return true;
        }
        unsigned entries = 0;
        do {
            white();
            if (object && !member(first)) {
                return false;
            }
            if (!object && ++entries > 64) {
                return large();
            }
            if (!value(depth + 1)) {
                return false;
            }
            white();
        } while (eat(','));
        used = first;
        return eat(end);
    }
};
} // namespace

bool valid_utf8(Text value) { return utf8(value); }
Status parse(Text input, char *strings, std::uint16_t *keys, Value &root, unsigned depth) noexcept {
    if (input.size() > text_limit) {
        return Status::too_large;
    }
    if (!utf8(input)) {
        return Status::invalid_utf8;
    }
    Parser p{input, strings, keys};
    p.white();
    const auto start = p.pos;
    if (p.peek() != '{' || !p.value(depth)) {
        return p.error;
    }
    root = {input.substr(start, p.pos - start), strings + start};
    p.white();
    return p.pos == input.size() ? Status::accept : Status::invalid_control;
}
Text Value::string() const { return is('"') ? json::decoded(decoded) : Text{}; }
Value Value::children() const {
    if (!is('{') && !is('[')) {
        return {};
    }
    Value result{raw.substr(1, raw.size() - 2), decoded + 1};
    while (!result.raw.empty() && space(result.raw.front())) {
        result.raw.remove_prefix(1);
        ++result.decoded;
    }
    return result;
}
// Skip one member name or value. Only called on successfully parsed slices.
Value Value::take() {
    std::size_t i = 0, nesting = 0;
    bool quoted = false;
    for (; i < raw.size(); ++i) {
        const char c = raw[i];
        if (quoted && c == '\\') {
            ++i;
        } else if (c == '"') {
            quoted = !quoted;
        } else if (!quoted) {
            if (c == '{' || c == '[') {
                ++nesting;
            } else if (c == '}' || c == ']') {
                --nesting;
            } else if (!nesting && (c == ',' || c == ':' || space(c))) {
                break;
            }
        }
    }
    Value result{raw.substr(0, i), decoded};
    while (i < raw.size() && (space(raw[i]) || raw[i] == ',' || raw[i] == ':')) {
        ++i;
    }
    raw.remove_prefix(i);
    decoded += i;
    return result;
}
Value Value::member(Text key) const {
    if (is('{')) {
        auto rest = children();
        while (!rest.raw.empty()) {
            const auto name = rest.take().string();
            const auto item = rest.take();
            if (name == key) {
                return item;
            }
        }
    }
    return {};
}
bool Value::integer(Clock &number) const {
    number = 0;
    for (char c : raw) {
        if (!digit(c) || number > 900719925474099ULL) {
            return false;
        }
        number = number * 10 + static_cast<unsigned>(c - '0');
    }
    return !raw.empty() && number <= 9007199254740991ULL;
}
} // namespace mikrobi::wire::json
