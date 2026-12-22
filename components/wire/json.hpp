#pragma once
#include "mikrobi/wire/event.hpp"

namespace mikrobi::wire::json {
// Only expose slices of a validated document. Decoded strings use the
// corresponding offset in scratch, with the two quotes paying for length.
struct Value {
    Text raw;
    const char *decoded{};
    bool is(char c) const { return !raw.empty() && raw.front() == c; }
    Text string() const;
    Value member(Text key) const;
    Value children() const;
    Value take();
    bool integer(Clock &number) const;
};
Status parse(Text input, char *strings, std::uint16_t *keys, Value &root,
             unsigned depth = 0) noexcept;
bool valid_utf8(Text value);
bool telemetry(const Value &map, bool marks);
} // namespace mikrobi::wire::json
