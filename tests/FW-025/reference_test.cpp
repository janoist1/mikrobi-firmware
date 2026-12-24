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

namespace {
// Shows one look after the other and compares each picture after 0.72 s.
template <std::size_t count>
void compare(const std::array<Look, count> &shown, const Style &style,
             const std::array<std::uint32_t, count> &expected) {
    const auto pool = std::make_unique<StripPool>();
    SteppedClock clock;
    const std::atomic<bool> closing{false};
    const desktop::PixelPool pixels{reinterpret_cast<const std::byte *>(pool.get()), eyes_pool, 2,
                                    sizeof(StripSlot)};
    const auto screen = std::make_unique<desktop::Screen>(
        clock, closing, pixels, desktop::Size{reference_size.width, reference_size.height},
        nullptr);
    EyesDisplay display{*screen, clock, *pool, Rig::config(reference_size, 25, style)};
    for (std::size_t i = 0; i < shown.size(); ++i) {
        CAPTURE(i);
        const auto start = i * 1'000'000;
        clock.set(start);
        REQUIRE(display.show(scripted(shown[i], 300 * static_cast<unsigned>(i))) ==
                hal::Status::ok);
        const auto allocations = allocation_count();
        display.sound(160);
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
} // namespace

// Pinned, approval pending.
TEST_CASE("reference pictures match on the desktop screen") {
    constexpr std::array<std::uint32_t, modern_looks.size()> expected{
        0xd760d6fdU, 0x81c53eb5U, 0x5d9394c5U, 0x48db8941U, 0xd40d4b35U, 0x1930fd65U,
        0x3442682dU, 0xd6582d05U, 0xef5acacdU, 0x5dfbbc8dU, 0x7edd45b5U, 0xc30ecc25U,
        0xf274dd85U, 0x993b9489U, 0x30a9549bU, 0x44c518e5U, 0x6fbb03bdU};
    compare(modern_looks, modern, expected);
}

TEST_CASE("the classic face matches its reference pictures") {
    constexpr std::array<std::uint32_t, looks.size()> expected{
        0xa8e1b0cdU, 0x0a70c32dU, 0x47603aabU, 0x7b9a16e1U, 0x63e3fde5U, 0xd7f655d5U, 0x109985b1U,
        0x1bee0970U, 0x9bc6edadU, 0x333e5a69U, 0x475b9b3aU, 0x64d817d9U, 0xad8273b5U, 0x30e16977U,
        0x2d089ad2U, 0x7f6cd10dU, 0xe56a33cdU, 0x6565aed5U, 0x75af001eU, 0x276c9394U, 0x523b2b39U,
        0x68116204U, 0xbc442681U, 0xb6257ebbU, 0xb56e2c7bU, 0x551fc3e6U, 0xb501dc3aU, 0x7a286773U};
    compare(looks, classic, expected);
}

TEST_CASE("the 32665 frame run reproduces every state digest") {
    constexpr unsigned total = 32'665;
    constexpr std::array<std::uint64_t, modern_looks.size()> expected{
        0x0a9b839279738baaU, 0xefa1d2b1474b994aU, 0x6315441daed3b258U, 0x473900d9c8777f89U,
        0x6ac545284d89f621U, 0x83fc10e68a40408aU, 0x1f3e9ea720c48088U, 0x2e965c10aa935800U,
        0x6e0c6a5646b81b4bU, 0x7c5dee9478433e30U, 0x46a6fdfb0cdd5e90U, 0xff23c37892194498U,
        0xa534cfdb3d61e5ecU, 0xc59acaddcaee16e5U, 0xeb974a8c6163c0aaU, 0x42b33a1f00a5fe5eU,
        0xc539645dfd40b14fU};
    const auto rig = std::make_unique<Rig>(reference_size, 25, modern);
    unsigned frames = 0;
    for (std::size_t i = 0; i < modern_looks.size(); ++i) {
        const unsigned count =
            total / modern_looks.size() + (i < total % modern_looks.size() ? 1 : 0);
        std::uint64_t digest = 0;
        for (unsigned tick = 0; tick < count; ++tick, ++frames) {
            rig->at(frames * frame_us);
            if (tick % 50 == 0) { // Every scripted change falls on such a tick.
                rig->show(scripted(modern_looks[i], tick));
            }
            rig->sound(static_cast<std::uint8_t>(tick * 97 % 256));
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
