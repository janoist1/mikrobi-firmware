#include <doctest.h>

#include <mbedtls/sha256.h>

#include <memory>

#include "fake_slots.hpp"
#include "mikrobi/update/trial.hpp"
#include "mikrobi/update/updater.hpp"

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::update;

namespace {
using Image = std::vector<std::uint8_t>;

struct RealHash final : Hash {
    RealHash() { mbedtls_sha256_init(&context); }
    ~RealHash() override { mbedtls_sha256_free(&context); }
    RealHash(const RealHash &) = delete;
    void begin() noexcept override { good = mbedtls_sha256_starts(&context, 0) == 0; }
    void add(const std::uint8_t *data, std::size_t size) noexcept override {
        good = good && mbedtls_sha256_update(&context, data, size) == 0;
    }
    bool finish(Digest &digest) noexcept override {
        return good && mbedtls_sha256_finish(&context, digest.data()) == 0;
    }
    mbedtls_sha256_context context;
    bool good = false;
};
Digest digest_of(const Image &image) {
    Digest digest{};
    mbedtls_sha256(image.data(), image.size(), digest.data(), 0);
    return digest;
}
std::string hex(const Digest &digest) {
    std::string out;
    for (const auto byte : digest) {
        out += "0123456789abcdef"[byte >> 4];
        out += "0123456789abcdef"[byte & 15];
    }
    return out;
}

// The server of SV-043, as far as docs/UPDATE.md describes it.
struct FakeServer final : Fetch {
    void offer(const Image &image, std::uint32_t with) {
        artifact = image;
        size = image.size();
        digest = hex(digest_of(image));
        selection = with;
        code = 200;
    }
    std::string manifest() const {
        return R"({"id":"a","board":")" + board + R"(","layout":")" + layout +
               R"(","build_id":"b2","size":)" + std::to_string(size) + R"(,"sha256":")" + digest +
               R"(","image_format":"esp-app","bootloader":"rollback","app":"mikrobi-1",)" +
               R"("pack":"none","store":"settings-v2","range":false,"selection":)" +
               std::to_string(selection) + "}";
    }
    void open(std::string_view path, const Limits &limits) noexcept override {
        asked.emplace_back(path);
        at = 0;
        lingering = 3; // Polls until it is closed.
        is_closing = false;
        if (path == "/mikrobi/v1/release") {
            const auto text = raw.empty() ? manifest() : raw;
            body.assign(text.begin(), text.end());
            answer = {code, static_cast<std::uint32_t>(body.size()), Type::json, retry_s};
            if (code != 200) {
                body.clear();
                answer.length = 0;
            }
            stops_at.reset();
        } else {
            CHECK(path == "/mikrobi/v1/artifacts/a");
            CHECK(limits.bytes == size);
            body = artifact;
            answer = {artifact_code, declared.value_or(static_cast<std::uint32_t>(body.size())),
                      Type::binary, retry_s};
            stops_at = lost_at;
        }
        if (body.size() > limits.bytes) {
            stops_at = 0;
        }
    }
    Got poll(std::uint8_t *output, std::size_t capacity) noexcept override {
        if (is_closing) {
            lingering -= lingering > 0 ? 1 : 0;
            return {Step::wait, 0};
        }
        if (stops_at && at >= *stops_at) {
            return {Step::failed, 0};
        }
        if (at == body.size()) {
            return {Step::end, 0};
        }
        auto count = std::min({capacity, piece, body.size() - at});
        count = stops_at ? std::min(count, *stops_at - at) : count;
        std::copy_n(body.begin() + static_cast<std::ptrdiff_t>(at), count, output);
        at += count;
        return {Step::data, count};
    }
    const Reply &reply() const noexcept override { return answer; }
    void close() noexcept override { is_closing = true; }
    bool closed() const noexcept override { return is_closing && lingering == 0; }

    Image artifact, body;
    std::size_t size = 0, at = 0, piece = 1000;
    std::string digest, raw, board = "t25s", layout = "t25s-dual-4m";
    std::uint32_t selection = 0, retry_s = 0;
    unsigned code = 204, artifact_code = 200;
    std::optional<std::uint32_t> declared;
    std::optional<std::size_t> lost_at, stops_at;
    std::vector<std::string> asked;
    Reply answer;
    int lingering = 0;
    bool is_closing = true;
};

constexpr Suits suits{"t25s", "t25s-dual-4m", "rollback", "mikrobi-1", "none", "settings-v2"};
constexpr Conditions quiet{false, false, 80, 100'000};
const Image old_image = make_image("mikrobi_firmware", 15'000, 1);
const Image new_image = make_image("mikrobi_firmware", 20'000, 2);
const Image legacy_image = make_image("xiaozhi", 18'000, 3);

// The robot over many starts. Slot 0 runs the old image, confirmed.
struct Robot {
    explicit Robot(bool keeps = true) : kept(keeps) {
        slots.place(0, old_image);
        slots.entries[0] = {1, SlotState::valid};
        start();
    }
    // The power can end again, so many changes after the bootloader is through.
    Boot start(Cause cause = Cause::ordinary, int ends_after = -1) {
        REQUIRE(slots.boot()); // Whatever happened, an app starts.
        supply.ends_before = ends_after < 0 ? -1 : supply.changes + ends_after;
        REQUIRE(slots.complete(slots.running));
        ledger.emplace(records, kept);
        ledger->load();
        SlotView view;
        slots.look(view);
        const auto boot = settle(cause, view, slots.running_app(), *ledger);
        updater =
            std::make_unique<Updater>(Updater::Parts{server, slots, hash, *ledger, records}, suits);
        return boot;
    }
    // One whole run.
    Refusal update(const Conditions &conditions = quiet) {
        if (updater->start(conditions)) {
            while (updater->active()) {
                step(conditions);
            }
        }
        return updater->refusal();
    }
    void step(const Conditions &conditions = quiet) { updater->poll(conditions); }
    Journal &journal() { return ledger->journal; }
    // Nothing changed: the old image runs, stays selected and is whole.
    void untouched() {
        CHECK(slots.running == 0);
        CHECK(slots.flash[0][0] == 0xE9);
        CHECK(std::equal(old_image.begin(), old_image.end(), slots.flash[0].begin()));
        CHECK(slots.next().has_value());
        CHECK(slots.entries[*slots.next()].slot() == 0);
        CHECK(slots.selects == 0);
        CHECK_FALSE(updater->restart_due());
    }

    const bool kept;
    Supply supply;
    PoweredRecords records{supply};
    FakeSlots slots{supply};
    FakeServer server;
    RealHash hash;
    std::optional<Ledger> ledger;
    std::unique_ptr<Updater> updater;
};
} // namespace

TEST_CASE("a release is loaded, checked, selected, tried and confirmed") {
    for (const std::size_t piece : {1U, 1000U, 4096U, 9000U}) {
        CAPTURE(piece);
        Robot robot;
        robot.server.piece = piece;
        robot.server.offer(new_image, 0);
        CHECK(robot.update() == Refusal::none);
        REQUIRE(robot.updater->restart_due());
        CHECK(robot.updater->progress() == 100);
        CHECK(robot.slots.running == 0);
        CHECK(robot.start(Cause::restarted).role == Role::update_trial);
        CHECK(robot.slots.running == 1);
        CHECK(robot.update() == Refusal::unconfirmed); // Not on top of a trial.
        CHECK(confirm(robot.slots, *robot.ledger));

        CHECK(robot.start().role == Role::confirmed);
        CHECK(robot.slots.running == 1);
        CHECK(robot.journal().outcome == Outcome::confirmed);
        const auto asked = robot.server.asked.size();
        CHECK(robot.update() == Refusal::none); // The same offer again.
        CHECK_FALSE(robot.updater->restart_due());
        CHECK(robot.server.asked.size() == asked + 1);

        // And the other way round, into the slot that is free now.
        robot.server.offer(old_image, 1);
        CHECK(robot.update() == Refusal::none);
        CHECK(robot.updater->restart_due());
        CHECK(robot.start(Cause::restarted).role == Role::update_trial);
        CHECK(robot.slots.running == 0);
    }
}

TEST_CASE("with records off no update is asked for, offered or started") {
    Robot robot(false);
    robot.server.offer(new_image, 1);
    CHECK(robot.update() == Refusal::records_off);
    CHECK(robot.server.asked.empty());
    CHECK(robot.records.writes == 0);
    CHECK(robot.supply.changes == 0);
    robot.untouched();
}

TEST_CASE("the power can go before any change of the flash") {
    int confirmed = 0, rolled_back = 0, cuts = 0;
    for (;; ++cuts) {
        CAPTURE(cuts);
        Robot robot;
        robot.server.offer(new_image, 1);
        robot.supply.ends_before = cuts;
        bool cut = false;
        // Each round is one start. The cut comes in one of the first two.
        for (int round = 0; round < 6 && robot.journal().last != 1; ++round) {
            robot.update();
            const int spent = robot.supply.changes;
            cut = cut || robot.supply.out;
            const int rest = cut ? -1 : cuts - spent;
            const auto boot = robot.start(cut ? Cause::ordinary : Cause::restarted, rest);
            CHECK_FALSE(boot.hold);
            if (boot.role == Role::update_trial) {
                CHECK(robot.slots.running == 1);
                confirm(robot.slots, *robot.ledger);
                cut = cut || robot.supply.out;
                robot.start();
            }
        }
        CHECK(robot.journal().last == 1);
        CHECK(robot.journal().attempts <= 1);
        SlotView view;
        robot.slots.look(view);
        CHECK(view.own() == SlotState::valid);
        if (robot.slots.running == 1) {
            CHECK(robot.journal().outcome == Outcome::confirmed);
            ++confirmed;
        } else {
            CHECK(robot.journal().outcome == Outcome::rolled_back);
            CHECK(robot.slots.complete(0));
            ++rolled_back;
        }
        if (!cut) {
            break;
        }
    }
    CHECK(cuts > 80);        // Every sector, page, entry and record.
    CHECK(rolled_back == 5); // From the boot selection to the mark, both included.
    CHECK(confirmed == cuts + 1 - rolled_back);
}

TEST_CASE("a file that is not the promised one is never selected") {
    auto flipped = new_image;
    flipped[17'000] ^= 1U;
    auto shorter = new_image;
    shorter.resize(19'000);
    const Image foreign = make_image("xiaozhi", 20'000, 2);
    const Image other_chip = make_image("mikrobi_firmware", 20'000, 2, 0);
    const Image tiny(100, 0xE9);
    auto damaged = new_image; // As promised, but no whole app.
    damaged[17'000] ^= 1U;

    const struct {
        const char *name;
        std::function<void(Robot &)> spoil;
        Refusal refusal;
    } table[] = {
        {"changed bytes", [&](Robot &robot) { robot.server.artifact = flipped; }, Refusal::digest},
        {"changed digest", [](Robot &robot) { robot.server.digest[5] ^= 1; }, Refusal::digest},
        {"truncated, honest length", [&](Robot &robot) { robot.server.artifact = shorter; },
         Refusal::transfer},
        {"truncated, wrong length",
         [&](Robot &robot) {
             robot.server.artifact = shorter;
             robot.server.declared = 20'000;
         },
         Refusal::transfer},
        {"connection lost", [](Robot &robot) { robot.server.lost_at = 12'345; }, Refusal::transfer},
        {"not found", [](Robot &robot) { robot.server.artifact_code = 404; }, Refusal::transfer},
        {"another project", [&](Robot &robot) { robot.server.offer(foreign, 1); }, Refusal::image},
        {"another chip", [&](Robot &robot) { robot.server.offer(other_chip, 1); }, Refusal::image},
        {"no app at all", [&](Robot &robot) { robot.server.offer(tiny, 1); }, Refusal::image},
        {"a damaged app", [&](Robot &robot) { robot.server.offer(damaged, 1); }, Refusal::image},
        {"a flash that does not write", [](Robot &robot) { robot.slots.broken_at = 9000; },
         Refusal::flash},
        {"a flash that reads back wrong", [](Robot &robot) { robot.slots.flip_at_read = 19'000; },
         Refusal::flash},
    };
    for (const auto &row : table) {
        CAPTURE(row.name);
        Robot robot;
        robot.server.offer(new_image, 1);
        row.spoil(robot);
        for (unsigned attempt = 1; attempt <= 3; ++attempt) {
            CHECK(robot.update() == row.refusal);
            CHECK(robot.journal().attempts == attempt);
            robot.untouched();
        }
        CHECK(robot.journal().outcome == Outcome::failed);
        // Not a fourth time, until a person selects again.
        CHECK(robot.update() == Refusal::none);
        robot.untouched();
        robot.slots.broken_at.reset();
        robot.slots.flip_at_read.reset();
        robot.server.lost_at.reset();
        robot.server.declared.reset();
        robot.server.artifact_code = 200;
        robot.server.offer(new_image, 2);
        CHECK(robot.update() == Refusal::none);
        CHECK(robot.updater->restart_due());
    }
}

TEST_CASE("an interrupted download starts from the first byte") {
    Robot robot;
    robot.server.offer(new_image, 1);
    robot.server.lost_at = 12'345;
    CHECK(robot.update() == Refusal::transfer);
    robot.server.lost_at.reset();
    CHECK(robot.update() == Refusal::none);
    CHECK(robot.updater->restart_due());
    CHECK(std::equal(new_image.begin(), new_image.end(), robot.slots.flash[1].begin()));
}

TEST_CASE("a manifest for another robot changes nothing but the memory of its selection") {
    const std::function<void(FakeServer &)> table[] = {
        [](FakeServer &server) { server.board = "other"; },
        [](FakeServer &server) { server.layout = "t25s-dual-2m"; },
        [](FakeServer &server) { server.size = FakeSlots::sector * 16 + 1; }, // Larger than a slot.
    };
    for (const auto &spoil : table) {
        Robot robot;
        robot.server.offer(new_image, 7);
        spoil(robot.server);
        CHECK(robot.update() == Refusal::incompatible);
        CHECK(robot.server.asked.size() == 1);
        CHECK(robot.journal().high == 7);
        CHECK(robot.journal().attempts == 0);
        robot.untouched();
        robot.server.offer(new_image, 6); // Older than what the owner chose last.
        robot.server.board = "t25s";
        robot.server.layout = "t25s-dual-4m";
        CHECK(robot.update() == Refusal::none);
        CHECK(robot.server.asked.size() == 2);
    }
    Robot robot;
    robot.server.offer(new_image, 1);
    robot.server.size = 3'670'017; // Over the limit of the contract.
    CHECK(robot.update() == Refusal::manifest);
    robot.server.raw = "{\"id\":\"a\"}";
    CHECK(robot.update() == Refusal::manifest);
    robot.server.raw = std::string(9000, ' ');
    CHECK(robot.update() != Refusal::none);
    CHECK(robot.journal().high == -1);
    robot.untouched();
}

TEST_CASE("one selection keeps one file") {
    Robot robot;
    robot.server.offer(new_image, 1);
    robot.server.lost_at = 5000;
    CHECK(robot.update() == Refusal::transfer);
    robot.server.lost_at.reset();
    robot.server.offer(make_image("mikrobi_firmware", 20'000, 5), 1);
    CHECK(robot.update() == Refusal::changed);
    robot.server.selection = 2;
    CHECK(robot.update() == Refusal::none);
    CHECK(robot.updater->restart_due());
    CHECK(robot.journal().attempts == 0);
}

TEST_CASE("an app that is not ours is overwritten only with the permission on this robot") {
    for (const auto &image : {legacy_image, make_image("stock", 18'000, 4)}) {
        Robot robot;
        robot.slots.place(1, image);
        robot.slots.entries[1] = {0, SlotState::none};
        const auto before = robot.slots.flash[1];
        robot.server.offer(new_image, 1);
        CHECK(robot.update() == Refusal::legacy);
        CHECK(robot.slots.flash[1] == before);
        CHECK(robot.server.asked.size() == 1); // Not even fetched.
        CHECK(robot.journal().attempts == 0);
        robot.untouched();
        robot.start();
        CHECK(robot.update() == Refusal::legacy);

        REQUIRE(allow_losing_foreign_image(robot.records));
        CHECK(robot.update() == Refusal::none);
        CHECK(robot.updater->restart_due());
    }
}

TEST_CASE("the robot updates only when it is quiet, powered and has memory") {
    const struct {
        Conditions conditions;
        Refusal refusal;
    } table[] = {{{true, true, 90, 100'000}, Refusal::conversation},
                 {{false, false, 39, 100'000}, Refusal::power},
                 {{false, false, Conditions::unmeasured, 100'000}, Refusal::power},
                 {{false, true, 90, 40 * 1024 - 1}, Refusal::memory},
                 {{false, false, 40, 40 * 1024}, Refusal::none},
                 {{false, true, 5, 100'000}, Refusal::none},
                 {{false, true, Conditions::unmeasured, 100'000}, Refusal::none}};
    for (const auto &row : table) {
        CAPTURE(text(row.refusal));
        CHECK(obstacle(row.conditions) == row.refusal);
        if (row.refusal == Refusal::none) {
            continue;
        }
        Robot before;
        before.server.offer(new_image, 1);
        CHECK(before.update(row.conditions) == row.refusal);
        CHECK(before.server.asked.empty());
        before.untouched();

        // The same in the middle, at every step.
        for (int steps = 0;; ++steps) {
            Robot robot;
            robot.server.offer(new_image, 1);
            REQUIRE(robot.updater->start(quiet));
            for (int i = 0; i < steps && robot.updater->active(); ++i) {
                robot.step();
            }
            if (robot.updater->restart_due()) {
                CHECK(steps > 30);
                break;
            }
            while (robot.updater->active()) {
                robot.step(row.conditions);
            }
            REQUIRE(robot.updater->refusal() == row.refusal);
            REQUIRE(robot.journal().attempts == 0); // Costs no try.
            robot.untouched();
            REQUIRE(robot.update() == Refusal::none);
            REQUIRE(robot.updater->restart_due());
        }
    }
}

TEST_CASE("a withdrawn offer is forgotten, and a server that cannot answer changes nothing") {
    Robot robot;
    robot.server.offer(new_image, 1);
    robot.server.lost_at = 5000;
    CHECK(robot.update() == Refusal::transfer);
    robot.server.code = 503;
    robot.server.retry_s = 90;
    CHECK(robot.update() == Refusal::server);
    CHECK(robot.updater->retry_s() == 90);
    CHECK(robot.journal().phase == Phase::offered);
    robot.server.code = 204;
    CHECK(robot.update() == Refusal::none);
    CHECK(robot.journal().phase == Phase::idle);
    CHECK(robot.journal().attempts == 1); // No way to get tries back.
    robot.untouched();
}

TEST_CASE("the image that runs already is settled without a download") {
    Robot robot;
    robot.server.offer(old_image, 3);
    CHECK(robot.update() == Refusal::none);
    CHECK(robot.server.asked.size() == 1);
    CHECK(robot.journal().last == 3);
    CHECK(robot.journal().outcome == Outcome::confirmed);
    robot.untouched();
}

TEST_CASE("no record, no flash: a full or broken store stops the update before a write") {
    for (const bool full : {true, false}) {
        CAPTURE(full);
        Robot robot;
        robot.server.offer(new_image, 1);
        robot.records.full = full;
        robot.records.broken = !full;
        if (!full) {
            robot.start();
        }
        const auto before = robot.slots.flash[1];
        CHECK(robot.update() == Refusal::records_failed);
        CHECK(robot.slots.flash[1] == before);
        robot.untouched();
    }
}

TEST_CASE("an update that dies on trial is tried once, and the robot before it goes on") {
    Robot robot;
    robot.server.offer(new_image, 1);
    robot.update();
    REQUIRE(robot.start(Cause::restarted).role == Role::update_trial);
    const auto boot = robot.start(Cause::crashed);
    CHECK(robot.slots.running == 0);
    CHECK(boot.took_over);
    CHECK_FALSE(boot.hold);
    CHECK(robot.update() == Refusal::none); // The offer still stands on the server.
    CHECK_FALSE(robot.updater->restart_due());
    CHECK(robot.start(Cause::crashed).hold); // This one is its own.

    robot.server.selection = 2; // A person selects again.
    robot.start();
    CHECK(robot.update() == Refusal::none);
    CHECK(robot.updater->restart_due());
}

TEST_CASE("a boot selection that cannot be written ends the selection") {
    Robot robot;
    robot.server.offer(new_image, 1);
    robot.slots.refuse_select = true;
    CHECK(robot.update() == Refusal::flash);
    CHECK(robot.journal().outcome == Outcome::rolled_back);
    CHECK(robot.start().role == Role::confirmed);
    CHECK(robot.slots.running == 0);
}
