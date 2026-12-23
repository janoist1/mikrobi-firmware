#include <doctest.h>

#include "mikrobi/board/panel.hpp"
#include "spy.hpp"

#include <algorithm>
#include <vector>

namespace {
using namespace mikrobi;
using hal::Status;
using Log = std::vector<std::string>;

struct Rig {
    test::Spy spy;
    std::vector<std::uint8_t> wire;
    board::Panel panel;

    explicit Rig(board::PanelShape shape, std::size_t bytes = 4096)
        : wire(bytes), panel(spy, shape, test::tuning, {wire.data(), wire.size()}) {}

    void ready() {
        REQUIRE(panel.init() == Status::ok);
        spy.log.clear();
    }
    Status finish() {
        auto status = panel.poll();
        for (int i = 0; status == Status::busy && i < 10'000; ++i) {
            spy.time += 50;
            status = panel.poll();
        }
        return status;
    }
};

hal::DisplayStrip strip(int x, int y, int width, int height, std::uint32_t padding = 0) {
    const auto stride = static_cast<std::uint32_t>(2 * width) + padding;
    return {{{}, stride * static_cast<std::uint32_t>(height)},
            static_cast<std::uint16_t>(x),
            static_cast<std::uint16_t>(y),
            static_cast<std::uint16_t>(width),
            static_cast<std::uint16_t>(height),
            stride};
}

const std::byte *bytes(const std::vector<std::uint16_t> &pixels) {
    return reinterpret_cast<const std::byte *>(pixels.data());
}
} // namespace

TEST_CASE("the panel starts with the standard commands around the tuning") {
    for (const auto &[shape, mode] :
         {std::pair{test::t25s_shape, "36 60"}, std::pair{test::synthetic_shape, "36 80"}}) {
        Rig rig{shape};
        CHECK(rig.panel.init() == Status::ok);
        CHECK(rig.spy.log ==
              Log{"01", "wait 120000", "11", "wait 120000", "3a 05", mode, "f1 12 34", "f2", "29"});
    }
}

TEST_CASE("a failed command stops the start of the panel") {
    // Every index of the sequence above that is a command.
    for (const int at : {0, 2, 4, 5, 6, 7, 8}) {
        Rig rig{test::t25s_shape};
        rig.spy.fail_at = at;
        CHECK(rig.panel.init() == Status::io_error);
        CHECK(static_cast<int>(rig.spy.log.size()) == at + 1);
        const std::vector<std::uint16_t> pixels(4);
        CHECK(rig.panel.begin(strip(0, 0, 2, 2), bytes(pixels)) == Status::unavailable);
    }
}

TEST_CASE("the high byte of a native pixel goes first") {
    Rig rig{test::t25s_shape};
    rig.ready();
    const std::vector<std::uint16_t> pixels{0x1234, 0xabcd};
    CHECK(rig.panel.begin(strip(0, 0, 2, 1), bytes(pixels)) == Status::ok);
    CHECK(rig.wire[0] == 0x12);
    CHECK(rig.wire[1] == 0x34);
    CHECK(rig.wire[2] == 0xab);
    CHECK(rig.wire[3] == 0xcd);
    CHECK(rig.finish() == Status::ok);
}

TEST_CASE("windows follow the rotation and the glass") {
    const std::vector<std::uint16_t> pixels(20 * 3);
    // Sideways and mirrored in the columns only, so nothing is shifted.
    Rig rig{test::t25s_shape};
    rig.ready();
    CHECK(rig.panel.begin(strip(276, 237, 20, 3), bytes(pixels)) == Status::ok);
    CHECK(rig.spy.log == Log{"2a 01 14 01 27", "2b 00 ed 00 ef", "send 2c 120"});
    // Upright with reversed rows: 320 rows of memory less 128 of glass come first.
    Rig other{test::synthetic_shape};
    other.ready();
    CHECK(other.panel.begin(strip(140, 125, 20, 3), bytes(pixels)) == Status::ok);
    CHECK(other.spy.log == Log{"2a 00 8c 00 9f", "2b 01 3d 01 3f", "send 2c 120"});
}

TEST_CASE("every pixel of the image has its own place on the glass") {
    // Both glasses in all eight orientations.
    for (int i = 0; i < 16; ++i) {
        CAPTURE(i);
        auto shape = i < 8 ? test::t25s_shape : test::synthetic_shape;
        shape.swap_xy = (i & 1) != 0;
        shape.mirror_x = (i & 2) != 0;
        shape.mirror_y = (i & 4) != 0;
        Rig rig{shape};
        rig.ready();
        const int width = shape.width();
        const int height = shape.height();
        std::vector<std::uint16_t> pixels(static_cast<std::size_t>(width * height));
        for (std::size_t at = 0; at < pixels.size(); ++at) {
            pixels[at] = static_cast<std::uint16_t>(at * 40503U);
        }
        REQUIRE(rig.panel.begin(strip(0, 0, width, height), bytes(pixels)) == Status::ok);
        REQUIRE(rig.finish() == Status::ok);
        CHECK_FALSE(rig.spy.overflowed);
        CHECK(rig.spy.written() == width * height);
        int wrong = 0;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                // How the glass is mounted, in its own coordinates.
                int column = shape.swap_xy ? y : x;
                int row = shape.swap_xy ? x : y;
                column = shape.mirror_x ? shape.native_width - 1 - column : column;
                row = shape.mirror_y ? shape.native_height - 1 - row : row;
                wrong +=
                    rig.spy.pixel(column, row) != pixels[static_cast<std::size_t>(y * width + x)]
                        ? 1
                        : 0;
            }
        }
        CHECK(wrong == 0);
    }
}

TEST_CASE("a padded strip goes out in chunks that fit the wire buffer") {
    Rig rig{test::t25s_shape, 600}; // Barely one row of the image, five rows of this strip.
    rig.ready();
    std::vector<std::uint16_t> pixels(52 * 12, 0xdead);
    for (std::size_t row = 0; row < 12; ++row) {
        std::fill_n(pixels.begin() + static_cast<std::ptrdiff_t>(row * 52), 50, 0x0700 + row);
    }
    CHECK(rig.panel.begin(strip(10, 20, 50, 12, 4), bytes(pixels)) == Status::ok);
    CHECK(rig.finish() == Status::ok);
    CHECK(rig.spy.log == Log{"2a 00 0a 00 3b", "2b 00 14 00 19", "send 2c 600", "2a 00 0a 00 3b",
                             "2b 00 1a 00 1f", "send 2c 600"});
    CHECK(rig.spy.written() == 600);
    const auto [column, row] = rig.spy.native(59, 31);
    CHECK(rig.spy.pixel(column, row) == 0x070b);
}

TEST_CASE("strips outside the image or their own extent are refused") {
    Rig rig{test::t25s_shape};
    const std::vector<std::uint16_t> pixels(296 * 2);
    const int width = test::t25s_shape.width();
    const int height = test::t25s_shape.height();
    CHECK(rig.panel.begin(strip(0, 0, 2, 2), bytes(pixels)) == Status::unavailable);
    rig.ready();
    CHECK(rig.panel.begin(strip(width - 1, 0, 2, 1), bytes(pixels)) == Status::invalid);
    CHECK(rig.panel.begin(strip(0, height - 1, 1, 2), bytes(pixels)) == Status::invalid);
    CHECK(rig.panel.begin(strip(65535, 0, 2, 1), bytes(pixels)) == Status::invalid);
    CHECK(rig.panel.begin(strip(0, 0, 0, 1), bytes(pixels)) == Status::invalid);
    CHECK(rig.panel.begin(strip(0, 0, 1, 0), bytes(pixels)) == Status::invalid);
    CHECK(rig.panel.begin(strip(0, 0, 2, 1), nullptr) == Status::invalid);
    auto narrow = strip(0, 0, 4, 2);
    narrow.stride_bytes = 7;
    CHECK(rig.panel.begin(narrow, bytes(pixels)) == Status::invalid);
    auto cut = strip(0, 0, 4, 2);
    cut.pixels.bytes = 15;
    CHECK(rig.panel.begin(cut, bytes(pixels)) == Status::invalid);
    CHECK(rig.spy.log.empty());
    CHECK(rig.panel.begin(strip(0, height - 1, width, 1), bytes(pixels)) == Status::ok);
}

TEST_CASE("the source is on loan until the last transfer has ended") {
    Rig rig{test::t25s_shape, 600};
    rig.ready();
    std::vector<std::uint16_t> pixels(50 * 12, 0x1111);
    REQUIRE(rig.panel.begin(strip(0, 0, 50, 12), bytes(pixels)) == Status::ok);
    CHECK(rig.panel.poll() == Status::busy);
    CHECK(rig.panel.begin(strip(0, 0, 1, 1), bytes(pixels)) == Status::busy);
    rig.spy.time += rig.spy.transfer_us;
    CHECK(rig.panel.poll() == Status::busy); // Starts the second half.
    CHECK(rig.spy.transfers.size() == 2);
    CHECK(rig.panel.poll() == Status::busy);
    rig.spy.time += rig.spy.transfer_us;
    CHECK(rig.panel.poll() == Status::ok);
    CHECK(rig.panel.poll() == Status::ok);
}

TEST_CASE("cancel returns the source at once and protects the wire buffer") {
    Rig rig{test::t25s_shape, 600};
    rig.ready();
    std::vector<std::uint16_t> pixels(50 * 12, 0x1111);
    REQUIRE(rig.panel.begin(strip(0, 0, 50, 12), bytes(pixels)) == Status::ok);
    rig.panel.cancel();
    CHECK(rig.panel.poll() == Status::cancelled);
    CHECK(rig.panel.begin(strip(0, 0, 1, 1), bytes(pixels)) == Status::busy);
    CHECK(rig.wire[0] == 0x11);
    rig.spy.time += rig.spy.transfer_us;
    CHECK(rig.panel.begin(strip(0, 0, 1, 1), bytes(pixels)) == Status::ok);
    CHECK(rig.spy.transfers.size() == 2); // The second half was never sent.
}

TEST_CASE("a transfer error ends the loan and a new strip may follow") {
    const std::vector<std::uint16_t> pixels(50 * 12, 0x1111);
    for (const int at : {0, 1, 2}) { // At once.
        Rig rig{test::t25s_shape, 600};
        rig.ready();
        rig.spy.fail_at = at;
        CHECK(rig.panel.begin(strip(0, 0, 50, 12), bytes(pixels)) == Status::io_error);
        CHECK(rig.panel.poll() == Status::io_error);
        CHECK(rig.panel.begin(strip(0, 0, 50, 12), bytes(pixels)) == Status::ok);
    }
    for (const int at : {3, 4, 5}) { // In the second half.
        Rig rig{test::t25s_shape, 600};
        rig.ready();
        rig.spy.fail_at = at;
        CHECK(rig.panel.begin(strip(0, 0, 50, 12), bytes(pixels)) == Status::ok);
        CHECK(rig.finish() == Status::io_error);
        CHECK(rig.panel.begin(strip(0, 0, 50, 12), bytes(pixels)) == Status::ok);
    }
}

TEST_CASE("a glass or buffer that cannot work is refused before the first command") {
    auto wide = test::t25s_shape;
    wide.native_width = 241;
    auto tall = test::t25s_shape;
    tall.native_height = 321;
    auto empty = test::t25s_shape;
    empty.native_width = 0;
    for (const auto &shape : {wide, tall, empty}) {
        Rig rig{shape};
        CHECK(rig.panel.init() == Status::unsupported);
        CHECK(rig.spy.log.empty());
    }
    Rig rig{test::t25s_shape, 591};
    CHECK(rig.panel.init() == Status::invalid);
    CHECK(rig.spy.log.empty());
}
