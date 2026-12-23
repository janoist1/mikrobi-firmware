#include <doctest.h>

#include "mikrobi/board/i2c_bus.hpp"
#include "spy.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace mikrobi;
using hal::Status;
using Log = std::vector<std::string>;

// A real lock and a device that notices a second user.
class SharedBus final : public test::Spy {
  public:
    std::atomic<int> users{};
    std::atomic<int> overlaps{};
    std::atomic<int> count{};

    bool lock_i2c(std::uint32_t) noexcept override {
        mutex_.lock();
        return true;
    }
    void unlock_i2c() noexcept override { mutex_.unlock(); }
    Status transfer_i2c(std::uint8_t, const std::uint8_t *, std::size_t, std::uint8_t *,
                        std::size_t, std::uint32_t) noexcept override {
        overlaps += users.fetch_add(1) != 0 ? 1 : 0;
        std::this_thread::sleep_for(std::chrono::microseconds(20));
        users.fetch_sub(1);
        ++count;
        return Status::ok;
    }

  private:
    std::mutex mutex_;
};

// Time passes while the other user has the bus.
class LateLock final : public test::Spy {
  public:
    explicit LateLock(std::uint64_t waits) : waits_(waits) {}
    std::uint32_t limit{};
    int unlocks{};

    bool lock_i2c(std::uint32_t) noexcept override {
        time += waits_;
        return true;
    }
    void unlock_i2c() noexcept override { ++unlocks; }
    Status transfer_i2c(std::uint8_t, const std::uint8_t *, std::size_t, std::uint8_t *,
                        std::size_t, std::uint32_t timeout_us) noexcept override {
        limit = timeout_us;
        return Status::ok;
    }

  private:
    const std::uint64_t waits_;
};

// Fails after a time.
class SlowDevice final : public test::Spy {
  public:
    explicit SlowDevice(std::uint64_t takes) : takes_(takes) {}
    Status transfer_i2c(std::uint8_t, const std::uint8_t *, std::size_t, std::uint8_t *,
                        std::size_t, std::uint32_t) noexcept override {
        time += takes_;
        return Status::io_error;
    }

  private:
    const std::uint64_t takes_;
};

const std::uint8_t out[]{1, 2};
} // namespace

TEST_CASE("each transfer holds the lock and gives it back, also after an error") {
    test::Spy spy;
    board::I2cBus bus{spy};
    std::uint8_t in[3]{};
    CHECK(bus.transfer(board::t25s::audio::i2c_address, out, 2, in, 3, 500) == Status::ok);
    CHECK(spy.log == Log{"lock", "i2c 10 2 3 500", "unlock"});

    spy.log.clear();
    spy.fail_at = 1;
    CHECK(bus.transfer(board::t25s::camera::i2c_address, out, 2, nullptr, 0, 500) ==
          Status::io_error);
    CHECK(spy.log == Log{"lock", "i2c 21 2 0 500", "unlock"});

    spy.log.clear();
    spy.fail_at = 0;
    CHECK(bus.transfer(board::t25s::audio::i2c_address, out, 2, in, 3, 500) == Status::timed_out);
    CHECK(spy.log == Log{"lock"});
}

TEST_CASE("the wait for the other user counts against the limit") {
    LateLock late{300};
    CHECK(board::I2cBus{late}.transfer(0x10, out, 2, nullptr, 0, 1000) == Status::ok);
    CHECK(late.limit == 700);
    CHECK(late.unlocks == 1);

    LateLock later{1000};
    CHECK(board::I2cBus{later}.transfer(0x10, out, 2, nullptr, 0, 1000) == Status::timed_out);
    CHECK(later.limit == 0); // No transfer.
    CHECK(later.unlocks == 1);
}

TEST_CASE("an error after the limit is a timeout and an earlier one is not") {
    SlowDevice slow{999};
    CHECK(board::I2cBus{slow}.transfer(0x10, out, 2, nullptr, 0, 1000) == Status::io_error);
    SlowDevice slower{1000};
    CHECK(board::I2cBus{slower}.transfer(0x10, out, 2, nullptr, 0, 1000) == Status::timed_out);
}

TEST_CASE("bad transfers never reach the bus") {
    test::Spy spy;
    board::I2cBus bus{spy};
    CHECK(bus.transfer(0x07, out, 2, nullptr, 0, 500) == Status::invalid);
    CHECK(bus.transfer(0x78, out, 2, nullptr, 0, 500) == Status::invalid);
    CHECK(bus.transfer(0x10, out, 0, nullptr, 0, 500) == Status::invalid);
    CHECK(bus.transfer(0x10, nullptr, 2, nullptr, 0, 500) == Status::invalid);
    CHECK(bus.transfer(0x10, out, 2, nullptr, 1, 500) == Status::invalid);
    CHECK(spy.log.empty());
}

TEST_CASE("codec and camera on two threads never overlap") {
    SharedBus shared;
    board::I2cBus bus{shared};
    const auto use = [&bus](std::uint8_t address) {
        for (int i = 0; i < 200; ++i) {
            bus.transfer(address, out, 2, nullptr, 0, 1000);
        }
    };
    std::thread codec{use, board::t25s::audio::i2c_address};
    std::thread camera{use, board::t25s::camera::i2c_address};
    codec.join();
    camera.join();
    CHECK(shared.count == 400);
    CHECK(shared.overlaps == 0);
}
