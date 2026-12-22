#include <doctest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <random>

#include "storage_fixture.hpp"

using mikrobi::hal::Status;
using mikrobi::host::StepFault;
using mikrobi::host::StorageStep;
using namespace mikrobi::test;

namespace {

constexpr std::size_t kCommitSteps = 5;
constexpr auto kPublishIndex = static_cast<std::size_t>(StorageStep::publish);
const std::string kOld(700, 'o');
const std::string kNew(900, 'n');

void write_old(const std::string &root) { REQUIRE(Device(root).write(1, kOld) == Status::ok); }

std::size_t file_count(const std::string &root) {
    return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator(root), {}));
}

} // namespace

TEST_CASE("a record commit syncs data before publication and the directory after it") {
    const TempDirectory temp;
    std::vector<StorageStep> steps;
    Device device(temp.path(), [&steps](StorageStep step) {
        steps.push_back(step);
        return StepFault::none;
    });
    REQUIRE(device.write(1, "value") == Status::ok);
    CHECK(steps == std::vector<StorageStep>{StorageStep::create_temp, StorageStep::write_temp,
                                            StorageStep::sync_temp, StorageStep::publish,
                                            StorageStep::sync_root});
}

TEST_CASE("power loss at any commit step leaves one whole record") {
    for (const auto fault : {StepFault::power_loss, StepFault::power_loss_unpublished}) {
        for (std::size_t step = 0; step < kCommitSteps; ++step) {
            CAPTURE(step);
            const auto published = step > kPublishIndex;
            const TempDirectory temp;
            write_old(temp.path());
            const auto files = file_count(temp.path());
            {
                Device device(temp.path(), mikrobi::host::storage_fault_at(step, fault));
                // Publication fixes the result, whatever happens to the device next.
                CHECK(device.write(1, kNew) == (published ? Status::ok : Status::unavailable));
                CHECK(device.transfers.all.back().bytes == (published ? kNew.size() : 0));
                CHECK(device.storage->durability_faults() == (published ? 1 : 0));
                CHECK_FALSE(device.pool.loaned(device.pool.buffer(0).handle));
                // The device is off until it restarts.
                CHECK_FALSE(device.storage->powered());
                CHECK(device.write(1, kNew) == Status::unavailable);
                CHECK(device.transfers.count() == 1);
            }
            // The rename is in the simulated directory only after its sync.
            const auto kept = published && fault == StepFault::power_loss;
            Device restarted(temp.path());
            CHECK(file_count(temp.path()) == files); // Before another write can tidy up.
            CHECK(restarted.read(1) == (kept ? kNew : kOld));
            CHECK(restarted.write(1, kNew) == Status::ok);
            CHECK(restarted.read(1) == kNew);
        }
    }
    const TempDirectory temp;
    CHECK(Device(temp.path(), mikrobi::host::storage_fault_at(kPublishIndex + 1,
                                                              StepFault::power_loss_unpublished))
              .write(1, kNew) == Status::ok);
    CHECK(Device(temp.path()).read(1) == "<not_found>"); // There was no earlier record.
}

TEST_CASE("a crash state that the host cannot establish ends the simulation") {
    // An undo without a backup, and a failed publication whose backup cannot be removed.
    for (const auto fault : {StepFault::power_loss_unpublished, StepFault::io_error}) {
        const auto unpublished = fault == StepFault::power_loss_unpublished;
        const TempDirectory temp;
        write_old(temp.path());
        const auto child = ::fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            Device device(temp.path(), [&](StorageStep step) {
                if (step != (unpublished ? StorageStep::sync_root : StorageStep::publish)) {
                    return StepFault::none;
                }
                const auto backup = temp.path() + "/previous.tmp";
                std::filesystem::remove(backup);
                if (!unpublished) {
                    std::filesystem::create_directory(backup);
                }
                return fault;
            });
            static_cast<void>(device.write(1, kNew));
            std::_Exit(0);
        }
        int state = 0;
        REQUIRE(::waitpid(child, &state, 0) == child);
        CHECK(WIFEXITED(state));
        CHECK(WEXITSTATUS(state) == mikrobi::host::kSimulationStopped);
    }
}

TEST_CASE("failed commits keep the previous record and leave no debris") {
    for (const auto fault : {StepFault::io_error, StepFault::no_space}) {
        const auto failure = fault == StepFault::io_error ? Status::io_error : Status::no_space;
        for (std::size_t step = 0; step < kCommitSteps; ++step) {
            CAPTURE(step);
            const auto published = step > kPublishIndex;
            const TempDirectory temp;
            write_old(temp.path());
            const auto files = file_count(temp.path());
            Device device(temp.path(), mikrobi::host::storage_fault_at(step, fault));
            // A failed directory sync cannot take the publication back. It only counts.
            CHECK(device.write(1, kNew) == (published ? Status::ok : failure));
            CHECK(device.storage->durability_faults() == (published ? 1 : 0));
            CHECK(device.storage->powered());
            CHECK(device.read(1) == (published ? kNew : kOld));
            CHECK(file_count(temp.path()) == files);
            CHECK(device.write(1, kNew) == Status::ok);
            CHECK(device.storage->durability_faults() == (published ? 1 : 0));
        }
    }
}

TEST_CASE("a read that cannot open its record says nothing about the record") {
    const TempDirectory temp;
    Device device(temp.path());
    REQUIRE(device.write(1, kOld) == Status::ok);
    std::string existing;
    std::string absent;
    Status written = Status::invalid;
    {
        const NoNewDescriptors exhausted;
        existing = device.read(1);
        absent = device.read(2);
        written = device.write(1, kNew);
        CHECK_FALSE(mikrobi::host::RobotRoot::open(temp.path()));
    }
    CHECK(existing == "<io_error>");
    CHECK(absent == "<io_error>");
    CHECK(written == Status::io_error);
    CHECK(device.read(1) == kOld);
}

TEST_CASE("the deadline stops a commit before publication but not after it") {
    const TempDirectory temp;
    write_old(temp.path());
    auto expire_at = StorageStep::publish;
    Device *running = nullptr;
    Device device(temp.path(), [&](StorageStep step) {
        if (step == expire_at) {
            running->clock.advance(100);
        }
        return StepFault::none;
    });
    running = &device;
    CHECK(device.write(1, kNew, 100) == Status::timed_out);
    CHECK(device.read(1) == kOld);
    expire_at = StorageStep::sync_root;
    CHECK(device.write(1, kNew, 200) == Status::ok);
    CHECK(device.clock.now().us == 200);
    CHECK(device.read(1) == kNew);
}

TEST_CASE("a commit that fails after its deadline times out") {
    const TempDirectory temp;
    write_old(temp.path());
    Device *running = nullptr;
    Device device(temp.path(), [&](StorageStep step) {
        if (step != StorageStep::write_temp) {
            return StepFault::none;
        }
        running->clock.advance(100);
        return StepFault::io_error;
    });
    running = &device;
    CHECK(device.write(1, kNew, 100) == Status::timed_out);
    CHECK(device.write(1, kNew, 300) == Status::io_error);
    CHECK(device.read(1) == kOld);
}

TEST_CASE("cancelled and expired storage work returns once without publishing") {
    const TempDirectory temp;
    write_old(temp.path());
    Device device(temp.path());
    auto &pool = device.pool;
    fill(pool, slot(pool, 0, kNew.size()), kNew);
    const auto write = [&](std::uint64_t sequence, std::uint64_t due_us) {
        return device.storage->write_record(request(1, sequence, due_us), {1},
                                            slot(pool, 0, kNew.size()),
                                            device.transfers.receiver());
    };
    REQUIRE(write(1, 50) == Status::ok);
    CHECK(write(2, 50) == Status::invalid); // The slot is on loan.
    device.clock.advance(50);
    CHECK(device.finish(device.transfers) == Status::timed_out);
    CHECK(write(2, 50) == Status::timed_out); // Already due, so rejected without a callback.
    REQUIRE(write(3, 90) == Status::ok);
    device.storage->cancel({1});
    device.storage->cancel({1});
    CHECK(pool.loaned(pool.buffer(0).handle)); // Until the callback.
    CHECK(device.finish(device.transfers) == Status::cancelled);
    CHECK_FALSE(pool.loaned(pool.buffer(0).handle));
    device.storage->poll();
    CHECK(device.transfers.count() == 2);
    CHECK(write(4, 90) == Status::stale);
    CHECK(Device(temp.path()).storage == nullptr); // Still held by the running device.
    device.storage.reset();
    CHECK(Device(temp.path()).read(1) == kOld); // Neither attempt reached the disk.
}

TEST_CASE("records larger than the buffer report no space") {
    const TempDirectory temp;
    Device device(temp.path());
    REQUIRE(device.write(1, "12345") == Status::ok);
    REQUIRE(device.storage->read_record(device.next(), {1}, slot(device.pool, 1, 4),
                                        device.transfers.receiver()) == Status::ok);
    CHECK(device.finish(device.transfers) == Status::no_space);
    CHECK(device.transfers.all.back().bytes == 0);
}

TEST_CASE("the previous record is secured before the last deadline check") {
    const TempDirectory temp;
    write_old(temp.path());
    std::string record;
    for (const auto &entry : std::filesystem::directory_iterator(temp.path())) {
        const auto name = entry.path().string();
        record = name.find("record-") != std::string::npos ? name : record;
    }
    std::vector<std::uintmax_t> links;
    Device device(temp.path(), [&](StorageStep step) {
        if (step == StorageStep::publish) {
            links.push_back(std::filesystem::hard_link_count(record));
        }
        return StepFault::none;
    });
    CHECK(device.write(1, kNew) == Status::ok);
    CHECK(links == std::vector<std::uintmax_t>{2}); // Only the rename is left to do.
    CHECK(device.read(1) == kNew);
    CHECK(std::filesystem::hard_link_count(record) == 1);
}

TEST_CASE("a write that cannot secure the previous record fails before publication") {
    const TempDirectory temp;
    write_old(temp.path());
    const auto files = file_count(temp.path());
    std::optional<NoNewDescriptors> exhausted;
    auto exhaust_at = StorageStep::sync_temp;
    Device device(temp.path(), [&](StorageStep step) {
        if (step == exhaust_at) {
            exhausted.emplace();
        }
        return exhausted && step == StorageStep::sync_root ? StepFault::power_loss_unpublished
                                                           : StepFault::none;
    });
    auto status = device.write(1, kNew);
    exhausted.reset(); // Reporting a failure needs a descriptor.
    CHECK(status == Status::io_error);
    CHECK(device.read(1) == kOld);
    CHECK(file_count(temp.path()) == files);

    // Once secured, the rollback needs nothing that could still fail.
    exhaust_at = StorageStep::publish;
    status = device.write(1, kNew);
    exhausted.reset();
    CHECK(status == Status::ok);
    device.storage.reset();
    CHECK(Device(temp.path()).read(1) == kOld);
}

TEST_CASE("a write never copies or replaces a foreign file") {
    const TempDirectory temp;
    const auto root = temp.make("robot");
    write_old(root);
    const auto record = root + "/record-00000001";
    const auto outside = temp.path() + "/outside";
    std::filesystem::rename(record, outside);
    SUBCASE("hard link") { std::filesystem::create_hard_link(outside, record); }
    SUBCASE("symlink") { std::filesystem::create_symlink(outside, record); }
    {
        Device device(root, mikrobi::host::storage_fault_at(kPublishIndex + 1,
                                                            StepFault::power_loss_unpublished));
        CHECK(device.write(1, kNew) == Status::corrupt);
        CHECK(device.storage->powered());
    }
    CHECK(Device(root).read(1) == "<corrupt>");
    CHECK(std::filesystem::file_size(outside) == kOld.size());
}

// Reference model: the step and the kind of the injected fault decide what each write reports and
// which value the key holds afterwards. A write without a fault succeeds.
struct Expected {
    Status status = Status::ok;
    bool stored = true;
    bool powered = true;
};

Expected expected_after(StorageStep step, StepFault fault) {
    const auto power_loss =
        fault == StepFault::power_loss || fault == StepFault::power_loss_unpublished;
    if (step == StorageStep::sync_root) {
        return {Status::ok, fault != StepFault::power_loss_unpublished, !power_loss};
    }
    return {power_loss                     ? Status::unavailable
            : fault == StepFault::no_space ? Status::no_space
                                           : Status::io_error,
            false, !power_loss};
}

TEST_CASE("seeded storage faults agree with the reference model") {
    constexpr std::uint32_t kSeed = 0x061;
    constexpr std::uint32_t kKeys = 2;
    std::vector<Status> replay[2];
    for (auto &statuses : replay) {
        const TempDirectory temp;
        std::mt19937 random(kSeed);
        std::vector<std::string> model(kKeys, "<not_found>");
        const auto check_all = [&model](Device &device) {
            for (std::uint32_t key = 0; key < kKeys; ++key) {
                CHECK(device.read(key) == model[key]);
            }
        };
        for (std::uint32_t boot = 0; boot < 60; ++boot) {
            CAPTURE(boot);
            Expected expected;
            Device device(temp.path(), [&, inject = mikrobi::host::seeded_storage_fault(
                                               kSeed + boot, 12)](StorageStep step) {
                const auto fault = inject(step);
                expected = fault == StepFault::none ? expected : expected_after(step, fault);
                return fault;
            });
            check_all(device); // What the last boot left behind.
            for (int action = 0; action < 3 && expected.powered; ++action) {
                const auto key = static_cast<std::uint32_t>(random() % kKeys);
                const std::string value(1 + random() % 1'000,
                                        static_cast<char>('a' + random() % 26));
                expected = {};
                statuses.push_back(device.write(key, value));
                CHECK(statuses.back() == expected.status);
                CHECK(device.storage->powered() == expected.powered);
                model[key] = expected.stored ? value : model[key];
                if (expected.powered) {
                    check_all(device);
                }
            }
        }
    }
    CHECK(replay[0] == replay[1]);
    for (const auto status :
         {Status::ok, Status::unavailable, Status::io_error, Status::no_space}) {
        CHECK(std::count(replay[0].begin(), replay[0].end(), status) > 0);
    }
}
