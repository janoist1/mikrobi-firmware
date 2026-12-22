#include "scenario.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <memory>

#include "FW-058/fakes/audio.hpp"
#include "clocks.hpp"
#include "doubles/scripted_ble.hpp"
#include "flash_region.hpp"
#include <doctest.h>

namespace harness {
namespace {
using namespace mikrobi;
using hal::Status;
constexpr hal::BlePeer peer{{1, 2, 3, 4, 5, 6}, true};
constexpr hal::BleCharacteristic data{{1}, {2}};
constexpr auto page = host::FlashRegion::page_bytes;

// FW-061's support header and FW-058 both define test::Events. Keep the two
// fixtures out of the same program and give each script a private robot root.
struct Scratch {
    std::string path =
        (std::filesystem::canonical(std::filesystem::temp_directory_path()) / "fw050-XXXXXX")
            .string();
    Scratch() { REQUIRE(::mkdtemp(path.data()) != nullptr); }
    ~Scratch() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    Scratch(const Scratch &) = delete;
    Scratch &operator=(const Scratch &) = delete;
};

struct Boot {
    host::SteppedClock clock;
    test::Pool pcm;
    test::CaptureFake capture{pcm, clock};
    test::Events<hal::CapturedAudio> captured;
    host::BufferPool pool{2, 1, 1};
    host::ScriptedBle radio{pool, clock, peer};
    std::optional<host::RobotRoot> root;
    std::optional<host::FlashRegion> flash;
    std::optional<unsigned> previous;
    std::uint64_t position = 0, sequence = 0, generation = 0;
    bool connected = false;
    std::size_t exchange = 0;

    explicit Boot(const std::string &path) : root(host::RobotRoot::open(path)) {
        REQUIRE(root);
        flash = host::FlashRegion::open(*root, host::FlashRegion::sector_bytes);
        REQUIRE(flash);
        REQUIRE(radio.set_value(data, {0}));
    }

    void block(unsigned counter, Observations &out) {
        if (previous) {
            hal::SampleDuration delta;
            REQUIRE(hal::counter_delta(*previous, counter, delta));
            REQUIRE(delta.value >= test::Pool::frames);
            REQUIRE(delta.value % test::Pool::frames == 0);
            out.missed += static_cast<unsigned>(delta.value / test::Pool::frames - 1);
            out.wraps += counter < *previous ? 1U : 0U;
            position += delta.value;
        }
        previous = counter;
        const auto request = test::make_request(1, ++sequence, clock.now().us + 501);
        REQUIRE(capture.capture(request, pcm.buffer(0), {16'000}, captured.receiver()) ==
                Status::ok);
        clock.advance(500);
        capture.complete(request.operation, {position});
        capture.poll();
        capture.late_completion(request.operation);
        capture.poll();
        REQUIRE(captured.count == 1);
        REQUIRE(pcm.owned_by_core(0));
        const auto &event = captured.values.front();
        out.completions.push_back(event.transfer.result.status);
        out.positions.push_back(event.first.value);
        captured.count = 0;
    }

    void connect() {
        test::Events<hal::Completion> result;
        REQUIRE(radio.connect(test::make_request(++generation, ++sequence, clock.now().us + 100),
                              peer, result.receiver()) == Status::ok);
        radio.poll();
        REQUIRE(result.count == 1);
        REQUIRE(result.values.front().status == Status::ok);
        connected = true;
    }

    void write(Step step, unsigned seed, Observations &out) {
        if (!connected) {
            connect();
        }
        if (step.op == Op::peer_loss) {
            auto loss = host::BleLoss::seeded(seed, 1);
            REQUIRE(loss);
            loss->exchange = exchange;
            radio.lose_link_at(loss);
        }
        const auto buffer = pool.buffer(0);
        *pool.core_data(buffer.handle) = static_cast<std::uint8_t>(out.peer_values.size() + 1);
        test::Events<hal::BufferCompletion> events;
        radio.script.push({Status::ok, step.value});
        REQUIRE(radio.write(test::make_request(generation, ++sequence, clock.now().us + 100), data,
                            buffer, events.receiver()) == Status::ok);
        REQUIRE(pool.loaned(buffer.handle));
        // Observe the last instant before readiness or expiry, whichever comes first.
        const auto due = std::min(step.value, 100U);
        if (due != 0) {
            clock.advance(due - 1);
            radio.poll();
            REQUIRE(events.count == 0);
            REQUIRE(pool.loaned(buffer.handle));
            clock.advance(1);
        }
        radio.poll();
        REQUIRE(events.count == 1);
        if (step.value > 100) {
            clock.advance(step.value - 100);
        }
        radio.poll();
        REQUIRE(events.count == 1);
        REQUIRE_FALSE(pool.loaned(buffer.handle));
        const auto status = events.values.front().result.status;
        if (status != Status::timed_out) {
            ++exchange;
        }
        connected = status != Status::disconnected;
        out.completions.push_back(status);
        const auto value = radio.value(data);
        REQUIRE(value);
        out.peer_values.push_back(value->at(0));
    }

    void inspect(Observations &out) const {
        std::array<std::uint8_t, page * 2> image{};
        std::uint32_t read = 0;
        out.completions.push_back(flash->read(0, image.data(), image.size(), read));
        REQUIRE(read == image.size());
        const auto end = std::find(image.begin(), image.end(), 0xff);
        REQUIRE(std::all_of(image.begin(), end, [](auto b) { return b == 0x55; }));
        REQUIRE(std::all_of(end, image.end(), [](auto b) { return b == 0xff; }));
        out.programmed.push_back(static_cast<unsigned>(end - image.begin()));
    }
};
} // namespace

Observations run_script(unsigned seed, std::initializer_list<Step> steps) {
    const Scratch temp;
    Observations out;
    auto boot = std::make_unique<Boot>(temp.path);
    for (auto step : steps) {
        switch (step.op) {
        case Op::advance:
            boot->clock.advance(step.value);
            break;
        case Op::block:
            boot->block(step.value, out);
            break;
        case Op::write:
        case Op::peer_loss:
            boot->write(step, seed, out);
            break;
        case Op::inspect:
            boot->inspect(out);
            break;
        case Op::program:
        case Op::interrupt: {
            std::array<std::uint8_t, page> bytes{};
            bytes.fill(0x55);
            const auto torn = step.op == Op::interrupt;
            const auto fault = torn ? host::StepFault::power_loss : host::StepFault::none;
            out.completions.push_back(boot->flash->program_page(torn ? page : 0, bytes.data(), page,
                                                                host::storage_fault_at(0, fault)));
            if (!torn) {
                break;
            }
        }
            [[fallthrough]];
        case Op::reset:
            boot.reset();
            boot = std::make_unique<Boot>(temp.path);
            ++out.resets;
            break;
        }
    }
    out.now_us = boot->clock.now().us;
    return out;
}
} // namespace harness
