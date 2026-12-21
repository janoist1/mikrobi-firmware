#include <doctest.h>

#include "doubles/scripted_ble.hpp"
#include "doubles/scripted_buttons.hpp"
#include "doubles/scripted_camera.hpp"
#include "doubles/scripted_power.hpp"
#include "doubles/scripted_wake.hpp"
#include "port_contract.hpp"
#include "storage_fixture.hpp"

using mikrobi::hal::Receiver;
using mikrobi::hal::Request;
using namespace mikrobi::test;

namespace {

// Host adapter for the contract: a stepped clock and slot 0 of one pool.
struct HostPort {
    mikrobi::host::SteppedClock clock;
    mikrobi::host::BufferPool pool{1, 1, 2048};
    PortUnderTest test;

    // `submit` starts the operation with a receiver that records into the contract's results.
    template <typename Event, typename Submit>
    void check(mikrobi::hal::AsyncPort &port, bool buffered, Submit submit) {
        test.port = &port;
        test.now = [this] { return clock.now(); };
        test.advance = [this](std::uint64_t us) { clock.advance(us); };
        test.submit = [this, submit](const Request &request) {
            return submit(request, Receiver<Event>{
                                       &test, [](void *context, const Event &event) noexcept {
                                           static_cast<PortUnderTest *>(context)->results.push_back(
                                               mikrobi::host::completion_of(event));
                                       }});
        };
        if (buffered) {
            test.owns_buffer = [this] { return !pool.loaned(pool.buffer(0).handle); };
        }
        check_async_port(test);
    }
};

} // namespace

TEST_CASE("file storage keeps the async port contract") {
    using mikrobi::hal::BufferCompletion;
    using mikrobi::hal::Completion;
    constexpr auto sector = mikrobi::host::FlashRegion::sector_bytes;
    const auto run = [](auto check) {
        const TempDirectory temp;
        HostPort host;
        const auto storage =
            mikrobi::host::FileStorage::open({temp.path(), 2 * sector, {}}, host.pool, host.clock);
        REQUIRE(storage != nullptr);
        check(host, *storage);
    };
    run([](HostPort &host, auto &storage) {
        host.check<BufferCompletion>(storage, true, [&](const Request &request, auto receiver) {
            return storage.write_record(request, {1}, host.pool.buffer(0), receiver);
        });
    });
    run([](HostPort &host, auto &storage) {
        host.check<BufferCompletion>(storage, true, [&](const Request &request, auto receiver) {
            return storage.program_flash(request, 0, host.pool.buffer(0), receiver);
        });
    });
    run([](HostPort &host, auto &storage) {
        host.check<Completion>(storage, false, [&](const Request &request, auto receiver) {
            return storage.erase_flash(request, {0, 2 * sector}, receiver);
        });
    });
}

TEST_CASE("scripted devices keep the async port contract") {
    SUBCASE("power") {
        HostPort host;
        mikrobi::host::ScriptedPower power(host.clock);
        host.check<mikrobi::hal::PowerState>(power, false,
                                             [&](const Request &request, auto receiver) {
                                                 return power.measure(request, receiver);
                                             });
    }
    SUBCASE("camera") {
        HostPort host;
        mikrobi::host::ScriptedCamera camera(host.pool, host.clock, {}, 7);
        host.check<mikrobi::hal::CameraFrame>(
            camera, true, [&](const Request &request, auto receiver) {
                return camera.capture(request, host.pool.buffer(0), receiver);
            });
    }
    SUBCASE("wake") {
        HostPort host;
        mikrobi::host::ScriptedWake wake(host.pool, host.clock);
        std::uint64_t first = 0;
        host.check<mikrobi::hal::WakeResult>(
            wake, true, [&](const Request &request, auto receiver) {
                const auto pcm = host.pool.buffer(0);
                const auto status = wake.infer(request, pcm, {first}, {16'000}, receiver);
                if (status == mikrobi::hal::Status::ok) {
                    first += pcm.bytes / mikrobi::hal::pcm16_frame_bytes;
                }
                return status;
            });
    }
    SUBCASE("BLE scan") {
        HostPort host;
        mikrobi::host::ScriptedBle ble(host.pool, host.clock, {});
        for (int scan = 0; scan < 8; ++scan) {
            REQUIRE(ble.advertise({2, 1, 6}));
        }
        host.check<mikrobi::hal::BleScanResult>(
            ble, false,
            [&](const Request &request, auto receiver) { return ble.scan(request, receiver); });
    }
    SUBCASE("buttons") {
        HostPort host;
        mikrobi::host::ScriptedButtons buttons(host.clock);
        host.check<mikrobi::hal::ButtonEvent>(
            buttons, false, [&](const Request &request, auto receiver) {
                const auto status = buttons.next(request, receiver);
                if (status == mikrobi::hal::Status::ok) {
                    buttons.schedule(mikrobi::hal::Button::primary,
                                     mikrobi::hal::ButtonEdge::pressed, host.clock.now());
                }
                return status;
            });
    }
}
