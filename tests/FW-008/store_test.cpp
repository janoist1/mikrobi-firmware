#include <doctest.h>

#include "storage_fake.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <string_view>
#include <type_traits>

#include "mikrobi/store/identity.hpp"

namespace {

using namespace mikrobi::store;
using namespace mikrobi::store::test;

void drain(Store &store) {
    for (std::size_t step = 0; store.busy() && step < record_capacity + 3; ++step) {
        store.poll();
    }
    REQUIRE_FALSE(store.busy());
}

Status load(Session &session) {
    REQUIRE(session.store.load(deadline) == Status::ok);
    drain(session.store);
    return session.store.diagnostics().last_result;
}

Status save(Session &session, const Settings &settings) {
    const auto admission = session.store.save(settings, deadline);
    if (admission != Status::ok) {
        return admission;
    }
    drain(session.store);
    return session.store.diagnostics().last_result;
}

Settings sample() {
    Settings settings{};
    settings.volume_percent = 17;
    settings.brightness_percent = 82;
    settings.mic_gain_db = 9;
    settings.wake_threshold = 901;
    REQUIRE(settings.device_name.assign("Lab"));
    settings.quiet_start_minute = 1320;
    settings.quiet_end_minute = 360;
    return settings;
}

Settings prior_view(Settings settings) {
    settings.quiet_start_minute = 0;
    settings.quiet_end_minute = 0;
    return settings;
}

bool same(const Settings &left, const Settings &right) {
    return left.volume_percent == right.volume_percent &&
           left.brightness_percent == right.brightness_percent &&
           left.mic_gain_db == right.mic_gain_db && left.wake_threshold == right.wake_threshold &&
           left.device_name.view() == right.device_name.view() &&
           left.quiet_start_minute == right.quiet_start_minute &&
           left.quiet_end_minute == right.quiet_end_minute;
}

Media v1_media() {
    Media media{};
    Session session(media, Revision::v1);
    REQUIRE(load(session) == Status::not_found);
    const auto first = prior_view(sample());
    REQUIRE(save(session, first) == Status::ok);
    return media;
}

Media v2_media() {
    auto media = v1_media();
    Session session(media);
    REQUIRE(load(session) == Status::ok);
    auto next = sample();
    next.volume_percent = 29;
    REQUIRE(save(session, next) == Status::ok);
    return media;
}

void put(Record &record, std::size_t offset, std::size_t width, std::uint64_t value) {
    for (std::size_t index = 0; index < width; ++index) {
        record.bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8));
    }
}

void repair_crc(Record &record) {
    // Reflected CRC-32/ISO-HDLC reference, using the standard polynomial.
    put(record, 18, 4, 0);
    std::uint32_t crc = 0xFFFFFFFF;
    for (std::size_t offset = 0; offset < record.size; ++offset) {
        auto byte = record.bytes[offset];
        for (int bit = 0; bit < 8; ++bit) {
            const bool feedback = ((crc ^ byte) & 1U) != 0;
            crc >>= 1;
            if (feedback) {
                crc ^= 0xEDB88320;
            }
            byte >>= 1;
        }
    }
    put(record, 18, 4, ~crc);
}

void check_prior(Media &media) {
    Session session(media);
    REQUIRE(load(session) == Status::ok);
    CHECK(same(session.store.settings(), prior_view(sample())));
    CHECK(session.store.diagnostics().rejected_records == 1);
}

void append_schema_three(Record &record, std::uint16_t minimum) {
    put(record, 4, 2, 3);
    put(record, 6, 2, minimum);
    record.bytes[record.size++] = 0xFE;
    put(record, 16, 2, record.size - 22U);
    repair_crc(record);
}

static_assert(!std::is_convertible_v<const NativeIdentity &, const LegacyRescueIdentity &>);
static_assert(!std::is_convertible_v<const LegacyRescueIdentity &, const NativeIdentity &>);
static_assert(std::is_same_v<decltype(&NativeIdentity::presence),
                             IdentityPresence (NativeIdentity::*)() const noexcept>);

template <typename IdentityPort> class IdentityFake final : public IdentityPort {
  public:
    explicit IdentityFake(std::uint8_t code) noexcept : code_(code) {}

  private:
    std::uint8_t probe_presence_code() const noexcept override { return code_; }

    std::uint8_t code_;
};

} // namespace

TEST_CASE("record layout matches independent bytes") {
    // Generated with Python struct.pack and zlib.crc32.
    constexpr std::array<std::uint8_t, 38> golden{
        0x4d, 0x4b, 0x53, 0x54, 2, 0,  1, 0, 1, 0,    0, 0, 0,   0,   0,   0,    0x10, 0,    0x1a,
        0xc2, 0x7a, 0x91, 17,   0, 82, 0, 9, 0, 0x85, 3, 3, 'L', 'a', 'b', 0x28, 5,    0x68, 1};
    Media media{};
    Session session(media);
    CHECK(session.store.save(sample(), deadline) == Status::unavailable);
    REQUIRE(load(session) == Status::not_found);
    CHECK(same(session.store.settings(), Settings{}));
    REQUIRE(save(session, sample()) == Status::ok);
    REQUIRE(media.slots[0].size == golden.size());
    CHECK(std::equal(golden.begin(), golden.end(), media.slots[0].bytes.begin()));
    CHECK(media.slots[1].size == 0);

    Session reboot(media);
    REQUIRE(load(reboot) == Status::ok);
    CHECK(same(reboot.store.settings(), sample()));
}

TEST_CASE("both readers recover at every write interruption") {
    const auto base = v1_media();
    auto next = sample();
    next.volume_percent = 29;
    const auto full = v2_media();
    REQUIRE(full.slots[1].size > 0);
    const auto steps = full.slots[1].size + 2;
    for (std::uint32_t cut = 0; cut <= steps; ++cut) {
        CAPTURE(cut);
        auto media = base;
        {
            Session writer(media);
            REQUIRE(load(writer) == Status::ok);
            CHECK(same(writer.store.settings(), prior_view(sample())));
            REQUIRE(writer.store.save(next, deadline) == Status::ok);
            REQUIRE(writer.port.write_steps() == steps);
            for (std::uint32_t step = 0; step < cut; ++step) {
                writer.store.poll();
            }
            CHECK(same(writer.store.settings(), cut == steps ? next : prior_view(sample())));
        }
        const bool durable = cut >= steps - 1;
        CHECK(media.slots[0].bytes == base.slots[0].bytes);
        const auto expected = durable ? next : prior_view(sample());
        Session modern(media);
        REQUIRE(load(modern) == Status::ok);
        CHECK(same(modern.store.settings(), expected));
        Session prior(media, Revision::v1);
        REQUIRE(load(prior) == Status::ok);
        CHECK(same(prior.store.settings(), prior_view(expected)));
        CHECK(media.forbidden_calls == 0);
    }
}

TEST_CASE("every bit of a corrupt newest record falls back") {
    const auto base = v2_media();
    for (std::size_t offset = 0; offset < base.slots[1].size; ++offset) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            CAPTURE(offset);
            CAPTURE(bit);
            auto media = base;
            media.slots[1].bytes[offset] ^= static_cast<std::uint8_t>(1U << bit);
            check_prior(media);
            Session prior(media, Revision::v1);
            REQUIRE(load(prior) == Status::ok);
            CHECK(same(prior.store.settings(), prior_view(sample())));
        }
    }
}

TEST_CASE("invalid settings ranges and name sizes preserve prior values") {
    auto media = v2_media();
    Session session(media);
    REQUIRE(load(session) == Status::ok);
    const auto committed = session.store.settings();
    constexpr std::array<std::uint16_t Settings::*, 6> fields{
        &Settings::volume_percent, &Settings::brightness_percent, &Settings::mic_gain_db,
        &Settings::wake_threshold, &Settings::quiet_start_minute, &Settings::quiet_end_minute};
    constexpr std::array<std::uint16_t, 6> maxima{100, 100, 30, 1000, 1439, 1439};
    for (std::size_t index = 0; index < fields.size(); ++index) {
        CAPTURE(index);
        auto bad = committed;
        bad.*fields[index] = static_cast<std::uint16_t>(maxima[index] + 1U);
        CHECK(save(session, bad) == Status::invalid);
        CHECK(same(session.store.settings(), committed));
    }
    auto name = committed.device_name;
    CHECK_FALSE(name.assign("1234567890123456789012345"));
    CHECK_FALSE(name.assign(""));
    CHECK_FALSE(name.assign("line\nbreak"));
    CHECK(name.view() == committed.device_name.view());
    CHECK(name.assign("123456789012345678901234"));
    CHECK(session.store.diagnostics().commits == 0);
    Session reboot(media);
    REQUIRE(load(reboot) == Status::ok);
    CHECK(same(reboot.store.settings(), committed));
}

TEST_CASE("malformed CRC valid records recover the previous slot") {
    struct Field {
        std::size_t offset;
        std::size_t width;
        std::uint64_t bad;
    };
    constexpr std::array<Field, 14> malformed{{
        {4, 2, 0},
        {6, 2, 0},
        {6, 2, 3},
        {8, 8, 0},
        {16, 2, 512},
        {22, 2, 101},
        {24, 2, 101},
        {26, 2, 31},
        {28, 2, 1001},
        {30, 1, 25},
        {31, 1, 0},
        {34, 2, 1440},
        {36, 2, 1440},
        {4, 2, 1},
    }};
    const auto base = v2_media();
    for (const auto &field : malformed) {
        CAPTURE(field.offset);
        CAPTURE(field.bad);
        auto media = base;
        put(media.slots[1], field.offset, field.width, field.bad);
        repair_crc(media.slots[1]);
        check_prior(media);
    }
    auto oversized = base;
    oversized.slots[1].size = record_capacity + 1;
    check_prior(oversized);
    auto truncated = base;
    truncated.slots[1].size = 21;
    check_prior(truncated);
    auto empty = base;
    empty.slots[0].size = 0;
    empty.slots[1].bytes[0] = 0;
    Session reset(empty);
    REQUIRE(load(reset) == Status::corrupt);
    CHECK(same(reset.store.settings(), Settings{}));
}

TEST_CASE("prior reader preserves newer records on attempted rewrite") {
    const auto base = v2_media();
    for (const auto minimum : {1U, 2U}) {
        CAPTURE(minimum);
        auto media = base;
        put(media.slots[1], 6, 2, minimum);
        repair_crc(media.slots[1]);
        Session prior(media, Revision::v1);
        REQUIRE(load(prior) == Status::ok);
        auto expected = prior_view(sample());
        expected.volume_percent = minimum == 1 ? 29 : 17;
        CHECK(same(prior.store.settings(), expected));
        CHECK(save(prior, expected) == Status::unsupported);
        CHECK(media.slots[0].bytes == base.slots[0].bytes);
        Session modern(media);
        REQUIRE(load(modern) == Status::ok);
        CHECK(modern.store.settings().volume_percent == 29);
        CHECK(modern.store.settings().quiet_start_minute == 1320);
    }
    auto older = v1_media();
    Session prior(older, Revision::v1);
    REQUIRE(load(prior) == Status::ok);
    CHECK(save(prior, sample()) == Status::invalid);
}

TEST_CASE("compatible newer records supply their known prefix and prevent rewrites") {
    for (const auto minimum : {std::uint16_t{1}, std::uint16_t{2}}) {
        CAPTURE(minimum);
        auto media = v2_media();
        Session writer(media);
        REQUIRE(load(writer) == Status::ok);
        auto next = sample();
        next.volume_percent = 74;
        REQUIRE(save(writer, next) == Status::ok);
        for (auto &slot : media.slots) {
            append_schema_three(slot, minimum);
        }
        const auto written = media.slots;
        Session reader(media);
        REQUIRE(load(reader) == Status::ok);
        CHECK(same(reader.store.settings(), next));
        CHECK(save(reader, sample()) == Status::unsupported);
        CHECK(media.slots[0].bytes == written[0].bytes);
        CHECK(media.slots[1].bytes == written[1].bytes);

        if (minimum == 1) {
            Session prior(media, Revision::v1);
            REQUIRE(load(prior) == Status::ok);
            CHECK(same(prior.store.settings(), prior_view(next)));
            CHECK(save(prior, prior_view(sample())) == Status::unsupported);
        }
    }
}

TEST_CASE("newer record minimum and prefix extent govern rollback") {
    auto media = v2_media();
    append_schema_three(media.slots[1], 3);
    Session reader(media);
    REQUIRE(load(reader) == Status::ok);
    CHECK(same(reader.store.settings(), prior_view(sample())));
    CHECK(save(reader, sample()) == Status::unsupported);
    media.slots[0].size = 0;
    CHECK(load(reader) == Status::unsupported);
    CHECK(same(reader.store.settings(), Settings{}));
    CHECK(save(reader, sample()) == Status::unsupported);

    auto truncated = v2_media();
    auto &record = truncated.slots[1];
    append_schema_three(record, 2);
    record.size -= 2; // The declared extent is one byte short of the end of the v2 prefix.
    put(record, 16, 2, record.size - 22U);
    repair_crc(record);
    check_prior(truncated);
}

TEST_CASE("failed operations keep the prior snapshot and preserve buffer ownership") {
    auto media = v2_media();
    Session writer(media);
    REQUIRE(load(writer) == Status::ok);
    const auto previous = writer.store.settings();
    writer.port.reject_writes = true;
    CHECK(save(writer, sample()) == Status::busy);
    writer.port.reject_writes = false;
    REQUIRE(writer.store.save(sample(), deadline) == Status::ok);
    writer.store.poll();
    CHECK(writer.store.load(deadline) == Status::busy);
    CHECK(writer.store.save(sample(), deadline) == Status::busy);
    writer.port.now_us = deadline.at.us;
    drain(writer.store);
    CHECK(writer.store.diagnostics().last_result == Status::timed_out);
    CHECK(writer.store.diagnostics().commits == 0);
    CHECK(same(writer.store.settings(), previous));
    Session reboot(media);
    REQUIRE(load(reboot) == Status::ok);
    CHECK(same(reboot.store.settings(), previous));

    writer.port.now_us = 0;
    writer.port.fail_second_read = true;
    CHECK(load(writer) == Status::io_error);
    CHECK(same(writer.store.settings(), previous));
    CHECK(save(writer, sample()) == Status::unavailable);
    writer.port.fail_second_read = false;
    REQUIRE(load(writer) == Status::ok);
    CHECK(save(writer, sample()) == Status::ok);
    CHECK(media.forbidden_calls == 0);
}

TEST_CASE("maximum commit sequence rejects wrap") {
    auto media = v2_media();
    put(media.slots[1], 8, 8, std::numeric_limits<std::uint64_t>::max() - 1U);
    repair_crc(media.slots[1]);
    Session writer(media);
    REQUIRE(load(writer) == Status::ok);
    REQUIRE(save(writer, sample()) == Status::ok);
    CHECK(std::all_of(media.slots[0].bytes.begin() + 8, media.slots[0].bytes.begin() + 16,
                      [](auto byte) { return byte == 0xFF; }));
    CHECK(save(writer, sample()) == Status::no_space);
    Session reboot(media);
    REQUIRE(load(reboot) == Status::ok);
    CHECK(same(reboot.store.settings(), sample()));
    CHECK(save(reboot, sample()) == Status::no_space);
}

TEST_CASE("cancelling either read preserves the prior snapshot") {
    for (const auto completed_reads : {0, 1}) {
        CAPTURE(completed_reads);
        auto media = v2_media();
        Session reader(media);
        REQUIRE(load(reader) == Status::ok);
        const auto previous = reader.store.settings();
        REQUIRE(reader.store.load(deadline) == Status::ok);
        if (completed_reads == 1) {
            reader.store.poll();
        }
        reader.port.cancel(generation);
        CHECK(reader.store.busy());
        drain(reader.store);
        CHECK(reader.store.diagnostics().last_result == Status::cancelled);
        CHECK(reader.store.diagnostics().loads == 1);
        CHECK(same(reader.store.settings(), previous));
        CHECK(save(reader, sample()) == Status::unavailable);
        Session reboot(media);
        REQUIRE(load(reboot) == Status::ok);
        CHECK(same(reboot.store.settings(), previous));
    }
}

TEST_CASE("write cancellation respects the publication boundary") {
    for (const bool published : {false, true}) {
        CAPTURE(published);
        auto media = v2_media();
        Session writer(media);
        REQUIRE(load(writer) == Status::ok);
        const auto previous = writer.store.settings();
        const auto next = sample();
        REQUIRE(writer.store.save(next, deadline) == Status::ok);
        const auto steps = writer.port.write_steps() - (published ? 1U : 2U);
        for (std::uint32_t step = 0; step < steps; ++step) {
            writer.store.poll();
        }
        CHECK(same(writer.store.settings(), previous));
        writer.port.cancel(generation);
        CHECK(writer.store.busy());
        drain(writer.store);
        const auto expected = published ? next : previous;
        CHECK(writer.store.diagnostics().last_result ==
              (published ? Status::ok : Status::cancelled));
        CHECK(writer.store.diagnostics().commits == (published ? 1U : 0U));
        CHECK(same(writer.store.settings(), expected));
        Session reboot(media);
        REQUIRE(load(reboot) == Status::ok);
        CHECK(same(reboot.store.settings(), expected));
    }
}

TEST_CASE("identity scopes report only presence status") {
    const IdentityFake<NativeIdentity> native(static_cast<std::uint8_t>(IdentityPresence::present));
    const IdentityFake<LegacyRescueIdentity> rescue(
        static_cast<std::uint8_t>(IdentityPresence::absent));
    CHECK(native.presence() == IdentityPresence::present);
    CHECK(rescue.presence() == IdentityPresence::absent);

    // Simulate an adapter putting a synthetic payload byte into its result code.
    const IdentityFake<NativeIdentity> bad_probe('Q');
    CHECK(bad_probe.presence() == IdentityPresence::unavailable);
}

TEST_CASE("diagnostics are numeric and settings never access other storage") {
    constexpr std::string_view marker = "Q7Z!";
    Media media{};
    Session writer(media);
    REQUIRE(load(writer) == Status::not_found);
    auto settings = sample();
    REQUIRE(settings.device_name.assign(marker));
    REQUIRE(save(writer, settings) == Status::ok);
    CHECK(load(writer) == Status::ok);
    const auto diagnostics = writer.store.diagnostics();
    // Four numeric members cannot carry text, so a new member has to be reviewed here.
    const auto &[loads, commits, rejected_records, last_result] = diagnostics;
    static_assert(std::is_same_v<decltype(loads), const std::uint32_t> &&
                  std::is_same_v<decltype(commits), const std::uint32_t> &&
                  std::is_same_v<decltype(rejected_records), const std::uint32_t> &&
                  std::is_same_v<decltype(last_result), const Status>);
    CHECK(loads == 2);
    CHECK(commits == 1);
    CHECK(rejected_records == 0);
    CHECK(last_result == Status::ok);
    CHECK(media.forbidden_calls == 0);
}

namespace {

void model_write(Media &media, Settings &expected, std::mt19937 &rng) {
    Session writer(media);
    const auto loaded = load(writer);
    REQUIRE((loaded == Status::ok || loaded == Status::not_found));
    CHECK(same(writer.store.settings(), expected));
    auto next = sample();
    next.volume_percent = static_cast<std::uint16_t>(rng() % 101);
    next.brightness_percent = static_cast<std::uint16_t>(rng() % 101);
    next.wake_threshold = static_cast<std::uint16_t>(rng() % 1001);
    next.quiet_start_minute = static_cast<std::uint16_t>(rng() % 1440);
    REQUIRE(writer.store.save(next, deadline) == Status::ok);
    const auto published_after = writer.port.write_steps() - 1U; // Delivery is the last step.
    const auto cut = rng() % (published_after + 2U);
    for (std::uint32_t step = 0; step < cut; ++step) {
        writer.store.poll();
    }
    CHECK(same(writer.store.settings(), cut > published_after ? next : expected));
    if (cut >= published_after) {
        expected = next;
    }
}

} // namespace

TEST_CASE("seeded crash reboot and reads agree with the reference model") {
    std::mt19937 rng(0x46573038);
    Media media{};
    Settings expected{};
    for (unsigned cycle = 0; cycle < 1000; ++cycle) {
        CAPTURE(cycle);
        model_write(media, expected, rng);
        Session reader(media, cycle % 2 == 0 ? Revision::v1 : Revision::v2);
        const auto loaded = load(reader);
        REQUIRE((loaded == Status::ok || loaded == Status::not_found));
        CHECK(same(reader.store.settings(), cycle % 2 == 0 ? prior_view(expected) : expected));
        CHECK(media.forbidden_calls == 0);
    }
}
