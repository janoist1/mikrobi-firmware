#include <doctest.h>

#include "../FW-058/fakes/audio.hpp"
#include "desktop.hpp"
#include "mikrobi/board/t25s.hpp"
#include "mikrobi/resources/block_pool.hpp"
#include "mikrobi/ui/boot.hpp"
#include "mikrobi/ui/raster.hpp"

#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <utility>

namespace {
using namespace mikrobi;
using namespace mikrobi::ui;
using namespace mikrobi::hal;

constexpr Deadline due{{100}};
constexpr std::uint16_t pool_id = 7;

struct Transfer {
    Request request{};
    DisplayStrip strip{};
    Receiver<BufferCompletion> receiver{};

    void deliver(Status status, std::uint32_t bytes) const {
        const BufferCompletion result{{request.operation, status}, strip.pixels.handle, bytes};
        receiver.notify(receiver.context, result);
    }
};

// Hold transfers until explicitly released. A success committed before a fence
// can reach the renderer much later. Replay also lets us inject malformed returns.
struct Sink final : Display {
    test::SteppedClock *advance_to_due{};
    Transfer last{};
    std::optional<Transfer> ready;
    Status admit = Status::ok;
    Status result = Status::ok;
    unsigned submissions{};
    unsigned polls{};
    Generation retired{};
    bool dispatching{};

    Status present(Request request, DisplayStrip strip,
                   Receiver<BufferCompletion> receiver) noexcept override {
        CHECK_FALSE(dispatching);
        CHECK(strip.valid_extent());
        CHECK(strip.pixels.handle.pool == pool_id);
        CHECK(strip.pixels.handle.slot < StripPool{}.size());
        CHECK(strip.pixels.bytes <= sizeof(StripSlot));
        CHECK(request.operation.generation.value > retired.value);
        ++submissions;
        last = {request, strip, receiver};
        return std::exchange(admit, Status::ok);
    }

    void cancel(Generation through) noexcept override {
        CHECK_FALSE(dispatching);
        retired.value = std::max(retired.value, through.value);
    }

    void poll() noexcept override {
        ++polls;
        if (ready) {
            if (advance_to_due) {
                advance_to_due->set(ready->request.deadline.at.us);
            }
            dispatching = true;
            ready->deliver(result, result == Status::ok ? ready->strip.pixels.bytes : 0);
            dispatching = false;
            ready.reset();
        }
    }
};

struct Rig {
    test::SteppedClock clock;
    Sink sink;
    StripPool pool{};
    BootDisplay display;

    explicit Rig(Geometry size = {32, 24}) : display(sink, clock, size, pool_id, pool) {}

    void finish(const Transfer &transfer, Status result = Status::ok) {
        sink.ready = transfer;
        sink.result = result;
        display.poll();
    }
};

} // namespace

TEST_CASE("strip primitives clip geometry and preserve guards") {
    std::array<std::uint16_t, 17> words{};
    Strip strip{words.data() + 1, 5, 3, 3};
    strip.rectangle({-1, 2, 8, 6}, 1);
    strip.rounded({0, 3, 5, 5}, 10, 2);
    strip.rectangle({4, 5, 3, 6}, 3);
    strip.rounded({0, 0, 0, 7}, 1, 4);
    strip.rectangle({std::numeric_limits<int>::max(), 3, 5, 1}, 4);
    const std::array<std::uint16_t, 17> expected{0, 1, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 0};
    CHECK(words == expected);
}

TEST_CASE("four faces have distinct headless eyes and marks") {
    constexpr desktop::Size panel{board::t25s::display::width, board::t25s::display::height};
    resources::BlockPool<std::uint16_t, StripSlot{}.size(), 2, 0> blocks;
    StripPool pool{};
    REQUIRE(blocks.initialize(&pool));
    auto first = blocks.try_claim(resources::BlockUse::media);
    auto second = blocks.try_claim(resources::BlockUse::media);
    REQUIRE(blocks.counts().owned == 2);
    const desktop::PixelPool pixels{reinterpret_cast<const std::byte *>(&pool), pool_id, 2,
                                    sizeof(StripSlot)};
    test::SteppedClock clock;
    std::atomic<bool> closing{false};
    auto screen = std::make_unique<desktop::Screen>(clock, closing, pixels, panel, nullptr);
    BootDisplay display{
        *screen, clock, {board::t25s::display::width, board::t25s::display::height}, pool_id, pool};
    constexpr std::array faces{Face::booting, Face::offline, Face::wake_acknowledged,
                               Face::failure};
    constexpr std::array<std::uint32_t, 4> expected{0x3170ee34U, 0x96af2431U, 0x77e84e35U,
                                                    0xd5499c02U};
    std::array<std::array<unsigned, 2>, 4> lit{};
    for (std::size_t i = 0; i < faces.size(); ++i) {
        REQUIRE(display.show(faces[i], {i + 1}, due) == Status::ok);
        for (int step = 0; step < panel.height && !display.drained(); ++step) {
            display.poll();
        }
        REQUIRE(display.drained());
        CHECK(display.feedback().presented == i + 1);
        CHECK(screen->frame().digest() == expected[i]);
        for (std::size_t p = 0; p < screen->frame().pixels.size(); ++p) {
            if (screen->frame().pixels[p] != 0) {
                ++lit[i][p / panel.width >= panel.height * 11 / 16 ? 1 : 0];
            }
        }
        for (std::size_t region = 0; region < 2; ++region) {
            CHECK(lit[i][region] > 0);
            for (std::size_t j = 0; j < i; ++j) {
                CHECK(lit[i][region] != lit[j][region]);
            }
        }
    }
    CHECK(blocks.release(first));
    CHECK(blocks.release(second));
}

TEST_CASE("odd geometry presents only after the final strip") {
    Rig rig({73, 61});
    auto &display = rig.display;
    REQUIRE(display.show(Face::offline, {7}, due) == Status::ok);
    for (unsigned i = 0; i < 3; ++i) {
        const auto &last = rig.sink.last;
        CHECK(last.request.operation == Operation{{7}, i + 1});
        CHECK(last.request.deadline.at.us == 100);
        CHECK(last.strip.x == 0);
        CHECK(last.strip.y == i * 28);
        CHECK(last.strip.width == 73);
        CHECK(last.strip.stride_bytes == 146);
        CHECK(last.strip.height == (i == 2 ? 5 : 28));
        CHECK(last.strip.pixels.bytes == last.strip.height * 146U);
        CHECK(display.feedback().presented == 0);
        CHECK(display.in_flight() == 1);
        rig.clock.set(33 * (i + 1));
        const auto previous = last;
        rig.finish(last);
        if (i == 0) {
            rig.finish(previous);
            CHECK(rig.sink.submissions == 2);
            CHECK(display.in_flight() == 1);
        }
    }
    CHECK(display.drained());
    CHECK(display.feedback().presented == 1);
    CHECK(display.feedback().last_presented.value == 7);
    CHECK(display.feedback().transfer_observed.us == 99);
    CHECK_FALSE(display.feedback().visible_on_panel.has_value());
}

TEST_CASE("a stalled strip leaves capture free and expires at equality") {
    Rig rig;
    auto &display = rig.display;
    test::AudioFixture audio;
    REQUIRE(display.show(Face::booting, {1}, due) == Status::ok);
    const auto held = rig.sink.last;
    for (unsigned i = 1; i <= 8; ++i) {
        rig.clock.set(i * 10);
        display.poll();
        CHECK(display.show(Face::offline, {i + 1}, due) == Status::busy);
        const auto request = test::make_request(1, i, 100);
        audio.clock.set(rig.clock.now().us);
        REQUIRE(audio.submit(request, 0) == Status::ok);
        audio.capture.complete(request.operation, {i * test::Pool::frames});
        audio.capture.poll();
        REQUIRE(audio.events.count == i);
        CHECK(audio.events.values[i - 1].transfer.result.status == Status::ok);
    }
    CHECK(rig.sink.polls == 8);
    CHECK(rig.sink.submissions == 1);
    CHECK(display.feedback().dropped == 8);
    CHECK(display.feedback().refused == 8);
    rig.clock.set(100);
    display.poll();
    CHECK(rig.sink.retired.value == 1);
    CHECK(display.in_flight() == 1);
    CHECK(display.feedback().dropped == 9);
    CHECK(display.feedback().late == 1);
    rig.finish(held, Status::timed_out);
    CHECK(display.drained());
    CHECK(display.feedback().dropped == 9);
    CHECK(display.feedback().presented == 0);
    CHECK(display.show(Face::failure, {10}, due) == Status::timed_out);
    CHECK(rig.sink.submissions == 1);
    CHECK(display.feedback().late == 2);
}

TEST_CASE("a success observed at the deadline is late") {
    Rig rig;
    REQUIRE(rig.display.show(Face::booting, {1}, due) == Status::ok);
    rig.sink.advance_to_due = &rig.clock;
    rig.finish(rig.sink.last);
    CHECK(rig.display.feedback().presented == 0);
    CHECK(rig.display.feedback().late == 1);
    CHECK(rig.display.feedback().dropped == 1);
    CHECK(rig.display.drained());
}

TEST_CASE("midframe refusal releases the slot and restarts at row zero") {
    Rig rig({64, 40});
    auto &display = rig.display;
    REQUIRE(display.show(Face::failure, {1}, due) == Status::ok);
    rig.sink.ready = rig.sink.last;
    rig.sink.poll(); // The desktop owner can also dispatch between renderer ticks.
    CHECK_FALSE(display.drained());
    display.cancel({0});
    rig.sink.admit = Status::busy;
    display.poll();
    CHECK(rig.sink.last.strip.y == 32);
    CHECK(display.drained());
    CHECK(display.feedback().presented == 0);
    CHECK(display.feedback().refused == 1);
    CHECK(display.feedback().dropped == 1);
    REQUIRE(display.show(Face::offline, {2}, due) == Status::ok);
    CHECK(rig.sink.last.strip.y == 0);
    for (int i = 0; i < 2; ++i) {
        rig.finish(rig.sink.last);
    }
    CHECK(display.drained());
    CHECK(display.feedback().presented == 1);
}

TEST_CASE("crossed fences retain both loans until matching returns") {
    Rig rig;
    auto &display = rig.display;
    REQUIRE(display.show(Face::booting, {1}, due) == Status::ok);
    const auto one = rig.sink.last;
    const auto held = rig.pool[one.strip.pixels.handle.slot];
    display.cancel({1});
    display.cancel({1});
    REQUIRE(display.show(Face::offline, {2}, due) == Status::ok);
    const auto two = rig.sink.last;
    CHECK(rig.pool[one.strip.pixels.handle.slot] == held);
    CHECK(one.strip.pixels.handle.slot != two.strip.pixels.handle.slot);
    display.cancel({2});
    CHECK(display.show(Face::failure, {3}, due) == Status::busy);
    CHECK(display.in_flight() == 2);
    CHECK(rig.sink.submissions == 2);
    rig.finish(one);
    CHECK(display.in_flight() == 1);
    REQUIRE(display.show(Face::wake_acknowledged, {4}, due) == Status::ok);
    const auto fresh = rig.sink.last;
    CHECK(fresh.strip.pixels.handle == one.strip.pixels.handle);
    display.cancel({2});
    rig.finish(one);
    auto wrong = fresh;
    ++wrong.strip.pixels.handle.pool;
    rig.finish(wrong);
    CHECK(display.in_flight() == 2);
    rig.finish(two, Status::cancelled);
    CHECK(display.in_flight() == 1);
    CHECK(display.feedback().presented == 0);
    rig.finish(fresh);
    CHECK(display.drained());
    CHECK(display.feedback().presented == 1);
    CHECK(display.feedback().dropped == 3);
    display.cancel({9});
    CHECK(display.show(Face::booting, {9}, due) == Status::stale);
}

TEST_CASE("bad transfers drop once and permit reuse") {
    Rig rig;
    auto &display = rig.display;
    rig.sink.admit = Status::unavailable;
    CHECK(display.show(Face::offline, {1}, due) == Status::unavailable);
    CHECK(display.drained());
    REQUIRE(display.show(Face::offline, {2}, due) == Status::ok);
    rig.finish(rig.sink.last, Status::io_error);
    REQUIRE(display.show(Face::offline, {3}, due) == Status::ok);
    auto short_write = rig.sink.last;
    short_write.strip.pixels.bytes -= 2;
    rig.finish(short_write);
    REQUIRE(display.show(Face::offline, {4}, due) == Status::ok);
    rig.finish(rig.sink.last, Status::timed_out);
    CHECK(display.feedback().late == 1);
    CHECK(display.feedback().refused == 1);
    CHECK(display.feedback().dropped == 4);
    CHECK(display.feedback().presented == 0);
    REQUIRE(display.show(Face::offline, {5}, due) == Status::ok);
    rig.finish(rig.sink.last);
    CHECK(display.feedback().presented == 1);
    CHECK(display.drained());
}

TEST_CASE("unrenderable geometry never loans storage") {
    Rig rig;
    for (auto size : {Geometry{0, 20}, Geometry{17, 0}, Geometry{15, 20}, Geometry{65535, 40}}) {
        BootDisplay display{rig.sink, rig.clock, size, pool_id, rig.pool};
        CHECK(display.show(Face::failure, {1}, due) == Status::invalid);
        CHECK(display.drained());
        CHECK(display.feedback().dropped == 1);
    }
    CHECK(rig.sink.submissions == 0);
}
