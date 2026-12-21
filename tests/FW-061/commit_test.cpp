#include <doctest.h>

#include <map>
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
    for (std::size_t step = 0; step < kCommitSteps; ++step) {
        CAPTURE(step);
        const TempDirectory temp;
        write_old(temp.path());
        {
            Device device(temp.path(),
                          mikrobi::host::storage_fault_at(step, StepFault::power_loss));
            CHECK(device.write(1, kNew) == Status::unavailable);
            CHECK(device.transfers.all.back().bytes == 0);
            CHECK_FALSE(device.pool.loaned(device.pool.buffer(0).handle));
            // The device is off until it restarts.
            CHECK(device.write(1, kNew) == Status::unavailable);
            CHECK(device.transfers.count() == 1);
        }
        Device restarted(temp.path());
        CHECK(restarted.read(1) == (step <= kPublishIndex ? kOld : kNew));
        CHECK(restarted.write(1, kNew) == Status::ok);
        CHECK(restarted.read(1) == kNew);
    }
}

TEST_CASE("failed commits keep the previous record and leave no debris") {
    for (const auto fault : {StepFault::io_error, StepFault::no_space}) {
        const auto expected = fault == StepFault::io_error ? Status::io_error : Status::no_space;
        for (std::size_t step = 0; step < kCommitSteps; ++step) {
            CAPTURE(step);
            const TempDirectory temp;
            write_old(temp.path());
            const auto files = file_count(temp.path());
            Device device(temp.path(), mikrobi::host::storage_fault_at(step, fault));
            CHECK(device.write(1, kNew) == expected);
            // A failed directory sync cannot take the publication back, see RobotRoot::replace.
            CHECK(device.read(1) == (step <= kPublishIndex ? kOld : kNew));
            CHECK(file_count(temp.path()) == files);
            CHECK(device.write(1, kNew) == Status::ok);
        }
    }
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

// Reference model: after any mix of faults and restarts a key holds the last acknowledged value,
// or the value of the one write whose outcome was a failure.
TEST_CASE("seeded storage faults agree with the reference model") {
    constexpr std::uint32_t kSeed = 0x061;
    std::vector<Status> replay[2];
    for (auto &statuses : replay) {
        const TempDirectory temp;
        std::mt19937 random(kSeed);
        std::map<std::uint32_t, std::string> model;
        for (std::uint32_t boot = 0; boot < 25; ++boot) {
            CAPTURE(kSeed);
            CAPTURE(boot);
            Device device(temp.path(), mikrobi::host::seeded_storage_fault(kSeed + boot, 12));
            for (int action = 0; action < 3; ++action) {
                const auto key = static_cast<std::uint32_t>(random() % 2);
                const std::string value(1 + random() % 1'000,
                                        static_cast<char>('a' + random() % 26));
                const auto status = device.write(key, value);
                statuses.push_back(status);
                if (status == Status::ok) {
                    model[key] = value;
                    continue;
                }
                Device *reader = &device;
                std::unique_ptr<Device> restarted;
                if (status == Status::unavailable) {
                    device.storage.reset();
                    restarted = std::make_unique<Device>(temp.path());
                    reader = restarted.get();
                }
                const auto stored = reader->read(key);
                const auto previous = model.count(key) != 0 ? model[key] : "<not_found>";
                CHECK((stored == previous || stored == value));
                if (stored == value) {
                    model[key] = value;
                }
                if (status == Status::unavailable) {
                    break;
                }
            }
        }
    }
    CHECK(replay[0] == replay[1]);
    CHECK(std::count(replay[0].begin(), replay[0].end(), Status::unavailable) > 0);
    CHECK(std::count(replay[0].begin(), replay[0].end(), Status::ok) > 0);
}
