#include "record.hpp"

#include "mikrobi/contract/contract.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mikrobi::store {

bool DeviceName::assign(std::string_view name) noexcept {
    if (name.empty() || name.size() > capacity ||
        !std::all_of(name.begin(), name.end(),
                     [](unsigned char ch) { return ch >= 0x20 && ch <= 0x7E; })) {
        return false;
    }
    std::array<char, capacity> next{};
    std::copy(name.begin(), name.end(), next.begin());
    bytes_ = next;
    size_ = name.size();
    return true;
}

namespace detail {
namespace {

constexpr std::array<std::uint8_t, 4> magic{0x4D, 0x4B, 0x53, 0x54};
constexpr std::size_t schema_offset = 4;
constexpr std::size_t minimum_offset = 6;
constexpr std::size_t sequence_offset = 8;
constexpr std::size_t length_offset = 16;
constexpr std::size_t crc_offset = 18;
constexpr std::size_t header_bytes = 22;
constexpr std::size_t number_bytes = 2;

struct Field {
    std::uint16_t Settings::*value;
    std::uint16_t maximum;
};

constexpr std::array<Field, 4> common{{
    {&Settings::volume_percent, 100},
    {&Settings::brightness_percent, 100},
    {&Settings::mic_gain_db, 30},
    {&Settings::wake_threshold, 1000},
}};
constexpr std::array<Field, 2> quiet_hours{{
    {&Settings::quiet_start_minute, 1439},
    {&Settings::quiet_end_minute, 1439},
}};
constexpr auto common_bytes = common.size() * number_bytes;
constexpr auto quiet_bytes = quiet_hours.size() * number_bytes;
static_assert(header_bytes + common_bytes + 1 + DeviceName::capacity + quiet_bytes <=
              record_capacity);

std::uint64_t get(const RecordBuffer &record, std::size_t offset, std::size_t width) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i) {
        value |= std::uint64_t{record[offset + i]} << (i * 8);
    }
    return value;
}

void put(RecordBuffer &record, std::size_t offset, std::size_t width,
         std::uint64_t value) noexcept {
    for (std::size_t i = 0; i < width; ++i) {
        record[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
    }
}

std::uint32_t crc32(const RecordBuffer &record, std::size_t bytes) noexcept {
    std::uint32_t crc = 0xFFFFFFFF;
    for (std::size_t i = 0; i < bytes; ++i) {
        if (i < crc_offset || i >= header_bytes) {
            crc ^= record[i];
        }
        for (int bit = 0; bit < 8; ++bit) {
            const auto mask = 0U - (crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

template <std::size_t N>
bool in_range(const Settings &settings, const std::array<Field, N> &fields) noexcept {
    return std::all_of(fields.begin(), fields.end(),
                       [&](Field field) { return settings.*(field.value) <= field.maximum; });
}

template <std::size_t N>
void encode_fields(RecordBuffer &record, std::size_t offset, const Settings &settings,
                   const std::array<Field, N> &fields) noexcept {
    for (const auto field : fields) {
        put(record, offset, number_bytes, settings.*(field.value));
        offset += number_bytes;
    }
}

template <std::size_t N>
bool decode_fields(const RecordBuffer &record, std::size_t offset, Settings &settings,
                   const std::array<Field, N> &fields) noexcept {
    for (const auto field : fields) {
        settings.*(field.value) = static_cast<std::uint16_t>(get(record, offset, number_bytes));
        offset += number_bytes;
    }
    return in_range(settings, fields);
}

bool decode_payload(const RecordBuffer &record, std::size_t bytes, Revision prefix, bool newer,
                    Settings &settings) noexcept {
    constexpr auto name_offset = header_bytes + common_bytes + 1;
    if (bytes < name_offset) {
        return false;
    }
    const auto name_size = record[name_offset - 1];
    const auto name_end = name_offset + name_size;
    const auto prefix_end = name_end + (prefix == Revision::v2 ? quiet_bytes : 0U);
    if (bytes < prefix_end || (!newer && bytes != prefix_end)) {
        return false;
    }
    const auto *name = reinterpret_cast<const char *>(record.data() + name_offset);
    if (!settings.device_name.assign({name, name_size}) ||
        !decode_fields(record, header_bytes, settings, common)) {
        return false;
    }
    return prefix == Revision::v1 || decode_fields(record, name_end, settings, quiet_hours);
}

} // namespace

bool valid(const Settings &settings, Revision revision) noexcept {
    if (!in_range(settings, common)) {
        return false;
    }
    if (revision == Revision::v1) {
        return settings.quiet_start_minute == 0 && settings.quiet_end_minute == 0;
    }
    return revision == Revision::v2 && in_range(settings, quiet_hours);
}

std::uint32_t encode(RecordBuffer &record, const Settings &settings, Revision revision,
                     std::uint64_t sequence) noexcept {
    MIKROBI_REQUIRE(sequence != 0 && valid(settings, revision));
    std::copy(magic.begin(), magic.end(), record.begin());
    put(record, schema_offset, 2, static_cast<std::uint16_t>(revision));
    put(record, minimum_offset, 2, 1);
    put(record, sequence_offset, 8, sequence);

    encode_fields(record, header_bytes, settings, common);
    auto end = header_bytes + common_bytes;
    const auto name = settings.device_name.view();
    record[end++] = static_cast<std::uint8_t>(name.size());
    for (const auto ch : name) {
        record[end++] = static_cast<std::uint8_t>(ch);
    }
    if (revision == Revision::v2) {
        encode_fields(record, end, settings, quiet_hours);
        end += quiet_bytes;
    }
    MIKROBI_ENSURE(end <= record.size());
    put(record, length_offset, 2, end - header_bytes);
    put(record, crc_offset, 4, crc32(record, end));
    return static_cast<std::uint32_t>(end);
}

Decoded decode(const RecordBuffer &record, std::uint32_t bytes, Revision reader) noexcept {
    if (bytes < header_bytes || bytes > record.size() ||
        !std::equal(magic.begin(), magic.end(), record.begin()) ||
        get(record, length_offset, 2) != bytes - header_bytes ||
        get(record, crc_offset, 4) != crc32(record, bytes)) {
        return {};
    }
    const auto schema = get(record, schema_offset, 2);
    const auto minimum = get(record, minimum_offset, 2);
    const auto sequence = get(record, sequence_offset, 8);
    if (schema == 0 || minimum == 0 || minimum > schema || sequence == 0) {
        return {};
    }
    const auto reader_version = static_cast<std::uint16_t>(reader);
    if (minimum > reader_version) {
        return {{}, sequence, hal::Status::unsupported, true};
    }

    const bool newer = schema > reader_version;
    const auto prefix = newer ? reader : static_cast<Revision>(schema);
    Settings settings{};
    if (!decode_payload(record, bytes, prefix, newer, settings)) {
        return {};
    }
    return {settings, sequence, hal::Status::ok, newer};
}

} // namespace detail
} // namespace mikrobi::store
