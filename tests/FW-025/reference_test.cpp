#include <doctest.h>

#include "../FW-061/allocation.hpp"
#include "desktop.hpp"
#include "panel.hpp"

#include <array>
#include <atomic>
#include <memory>

using namespace mikrobi;
using namespace mikrobi::test;
using namespace mikrobi::ui;

namespace {

constexpr std::array<std::string_view, 3> captions{
    "Jó reggelt! Az árvíztűrő tükörfúrógép ma is működik.", "", "Őszi üdvözlet a robottól: „ÉLJ!”"};

// The reference input for one tick of one look. Synthetic text only.
VisibleState scripted(const Look &look, unsigned tick) {
    VisibleState state{look.activity, look.emotion};
    state.jobs = static_cast<std::uint8_t>(tick / 200 % 12);
    state.caption = captions[tick / 150 % captions.size()];
    state.transit = tick / 500 % 2 == 0 ? "4-es villamos 3 perc" : "";
    return state;
}

} // namespace

// Pinned, approval pending. The pictures are original and make no claim about the legacy ones.
TEST_CASE("reference pictures match on the desktop screen") {
    constexpr std::array<std::uint32_t, looks.size()> expected{
        0xd760d6fdU, 0x81c53eb5U, 0x5d9394c5U, 0x48db8941U, 0xd40d4b35U, 0xdbcb13bdU,
        0x3442682dU, 0xd6582d05U, 0xe5bf19e5U, 0xb18222ddU, 0x8fdc0735U, 0xc4522625U,
        0xf3ae07cdU, 0x0ab15c39U, 0x0a4eaf63U, 0x31820205U, 0x769278d5U};
    const auto pool = std::make_unique<StripPool>();
    SteppedClock clock;
    const std::atomic<bool> closing{false};
    const desktop::PixelPool pixels{reinterpret_cast<const std::byte *>(pool.get()), eyes_pool, 2,
                                    sizeof(StripSlot)};
    const auto screen = std::make_unique<desktop::Screen>(
        clock, closing, pixels, desktop::Size{reference_size.width, reference_size.height},
        nullptr);
    EyesDisplay display{*screen, clock, *pool, Rig::config(reference_size, 25)};
    for (std::size_t i = 0; i < looks.size(); ++i) {
        CAPTURE(i);
        const auto start = i * 1'000'000;
        clock.set(start);
        REQUIRE(display.show(scripted(looks[i], 300 * static_cast<unsigned>(i))) ==
                hal::Status::ok);
        const auto allocations = allocation_count();
        for (std::uint64_t t = 0; t <= 720'000; t += frame_us) {
            clock.set(start + t);
            display.poll();
            for (int step = 0; step < 100 && !display.drained(); ++step) {
                display.poll();
            }
        }
        CHECK(allocation_count() == allocations);
        REQUIRE(display.drained());
        CHECK(screen->frame().digest() == expected[i]);
    }
}

TEST_CASE("the 32665 frame run reproduces every state digest") {
    constexpr unsigned total = 32'665;
    constexpr std::array<std::uint64_t, looks.size()> expected{
        0x0a9b839279738baaU, 0xefa1d2b1474b994aU, 0x6315441daed3b258U, 0x473900d9c8777f89U,
        0x6ac545284d89f621U, 0xa4cd37c7acb0a87dU, 0x1f3e9ea720c48088U, 0x2e965c10aa935800U,
        0xcbe0d52865f4938cU, 0x1063091826f31c09U, 0x3bf9bbab0cc4c53cU, 0x976c8fb7dc5d7e50U,
        0x28b39abb6d19c734U, 0x43ee5026d3fcbba0U, 0xbf79ae5afb8fdb9bU, 0x82969ecc1555c74aU,
        0xeb3326e95cbc4831U};
    const auto rig = std::make_unique<Rig>();
    unsigned frames = 0;
    for (std::size_t i = 0; i < looks.size(); ++i) {
        const unsigned count = total / looks.size() + (i < total % looks.size() ? 1 : 0);
        std::uint64_t digest = 0;
        for (unsigned tick = 0; tick < count; ++tick, ++frames) {
            rig->at(frames * frame_us);
            if (tick % 50 == 0) { // Every scripted change falls on such a tick.
                rig->show(scripted(looks[i], tick));
            }
            rig->settle();
            digest = (digest ^ rig->panel.hash) * 0x100000001b3U;
            if (frames % 61 == 0) {
                REQUIRE(rig->panel.pixels == rig->expected(frames * frame_us));
            }
        }
        CAPTURE(i);
        CHECK(digest == expected[i]);
        rig->panel.submitted.erase(rig->panel.submitted.begin(), rig->panel.submitted.end() - 1);
    }
    CHECK(frames == total);
    CHECK(rig->panel.pixels == rig->expected((total - 1) * frame_us));
    CHECK(rig->display.feedback().dropped == 0);
    CHECK(rig->display.feedback().skipped == 0);
}
