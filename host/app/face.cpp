#include "face.hpp"

#include <algorithm>
#include <cstddef>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::app {
namespace {

struct Look {
    const char *name;
    std::uint16_t color;
    std::uint16_t openness; // Eye height in 1/16 of the panel.
};
constexpr std::array<Look, 8> looks{{{"neutral", 0xffff, 6},
                                     {"attention", 0xffff, 9},
                                     {"listening", 0x07e0, 8},
                                     {"thinking", 0x07ff, 4},
                                     {"buffering", 0x051f, 5},
                                     {"speaking", 0xffe0, 7},
                                     {"sleeping", 0x4208, 1},
                                     {"error", 0xf800, 3}}};

const Look &look(Expression expression) noexcept {
    return looks[static_cast<std::size_t>(expression)];
}

} // namespace

const char *name(Expression expression) noexcept { return look(expression).name; }

void PlaceholderFace::show(Expression expression, std::string_view caption) noexcept {
    if (expression != expression_ || captioned_ == caption.empty() || sequence_ == 0) {
        expression_ = expression;
        captioned_ = !caption.empty();
        row_ = 0;
    }
}

void PlaceholderFace::draw() const noexcept {
    MIKROBI_REQUIRE(!loaned_ && row_ < panel_.height);
    const auto &current = look(expression_);
    const unsigned half = panel_.height * current.openness / 32U;
    const unsigned middle = panel_.height / 2U;
    for (unsigned line = 0; line < strip_rows; ++line) {
        const unsigned y = row_ + line;
        auto *pixels = pixels_ + std::size_t{line} * panel_.width;
        std::fill_n(pixels, panel_.width, std::uint16_t{0});
        const unsigned eye = panel_.width / 5U;
        if (y + half >= middle && y < middle + half) {
            std::fill_n(pixels + eye, eye, current.color);
            std::fill_n(pixels + std::size_t{3} * eye, eye, current.color);
        }
        if (captioned_ && y + 2U * strip_rows >= panel_.height && y + strip_rows < panel_.height) {
            std::fill_n(pixels + eye, std::size_t{3} * eye, std::uint16_t{0x8410});
        }
    }
}

void PlaceholderFace::poll() noexcept {
    display_.poll();
    if (closed_ || loaned_ || row_ >= panel_.height) {
        return;
    }
    draw();
    const auto rows =
        std::min<std::uint16_t>(strip_rows, static_cast<std::uint16_t>(panel_.height - row_));
    const std::uint32_t stride = panel_.width * 2U;
    const hal::DisplayStrip strip{{slot_, stride * rows}, 0, row_, panel_.width, rows, stride};
    const hal::Receiver<hal::BufferCompletion> done{
        this, [](void *self, const hal::BufferCompletion &) noexcept {
            static_cast<PlaceholderFace *>(self)->loaned_ = false;
        }};
    // A closing desktop refuses strips. Try again only when there is something new to show.
    // The port calls back only from its poll, never from here.
    loaned_ =
        display_.present({{{1}, ++sequence_}, {{UINT64_MAX}}}, strip, done) == hal::Status::ok;
    row_ = loaned_ ? static_cast<std::uint16_t>(row_ + rows) : panel_.height;
}

} // namespace mikrobi::app
