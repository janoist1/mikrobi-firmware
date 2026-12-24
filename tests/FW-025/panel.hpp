#ifndef MIKROBI_TESTS_FW025_PANEL_HPP
#define MIKROBI_TESTS_FW025_PANEL_HPP

#include <doctest.h>

#include "../FW-058/fakes/audio.hpp"
#include "mikrobi/board/t25s.hpp"
#include "mikrobi/ui/eyes_display.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mikrobi::test {

constexpr std::uint16_t eyes_pool = 9;
constexpr std::uint64_t frame_us = 80'000;
// The pinned digests belong to the panel of the T25S.
constexpr ui::Geometry reference_size{board::t25s::display::width, board::t25s::display::height};

struct Look {
    ui::Activity activity;
    ui::Emotion emotion;
};

constexpr ui::Style classic{ui::EyeStyle::classic, ui::MouthStyle::classic, ui::Palette::classic};
constexpr ui::Style modern{ui::EyeStyle::modern, ui::MouthStyle::modern, ui::Palette::modern};

// Every activity, then every other emotion while speaking, as far as the modern eyes tell them
// apart.
constexpr std::array<Look, 17> modern_looks{{
    {ui::Activity::neutral, ui::Emotion::neutral},
    {ui::Activity::attention, ui::Emotion::neutral},
    {ui::Activity::listening, ui::Emotion::neutral},
    {ui::Activity::thinking, ui::Emotion::neutral},
    {ui::Activity::buffering, ui::Emotion::neutral},
    {ui::Activity::speaking, ui::Emotion::neutral},
    {ui::Activity::sleeping, ui::Emotion::neutral},
    {ui::Activity::error, ui::Emotion::neutral},
    {ui::Activity::speaking, ui::Emotion::happy},
    {ui::Activity::speaking, ui::Emotion::laughing},
    {ui::Activity::speaking, ui::Emotion::sad},
    {ui::Activity::speaking, ui::Emotion::angry},
    {ui::Activity::speaking, ui::Emotion::surprised},
    {ui::Activity::speaking, ui::Emotion::loving},
    {ui::Activity::speaking, ui::Emotion::winking},
    {ui::Activity::speaking, ui::Emotion::confused},
    {ui::Activity::speaking, ui::Emotion::relaxed},
}};

// Every activity, then every other emotion while speaking.
constexpr std::array<Look, 7 + ui::emotion_count> looks = [] {
    std::array<Look, 7 + ui::emotion_count> all{};
    for (std::size_t i = 0; i != all.size(); ++i) {
        all[i] = i <= 7 ? Look{static_cast<ui::Activity>(i), ui::Emotion::neutral}
                        : Look{ui::Activity::speaking, static_cast<ui::Emotion>(i - 7)};
    }
    return all;
}();

// Eyes, mouth and colors in every combination.
constexpr std::array<ui::Style, 8> styles = [] {
    std::array<ui::Style, 8> all{};
    for (unsigned i = 0; i != all.size(); ++i) {
        all[i] = {static_cast<ui::EyeStyle>(i & 1U), static_cast<ui::MouthStyle>(i >> 1U & 1U),
                  static_cast<ui::Palette>(i >> 2U)};
    }
    return all;
}();

using Picture = std::vector<std::uint16_t>;

inline Picture picture(const ui::Scene &scene, ui::Geometry size) {
    Picture pixels(std::size_t{size.width} * size.height);
    ui::paint(scene, {0, 0, size.width, size.height}, pixels.data());
    return pixels;
}

// A panel with one transfer slot. Pixels arrive when a transfer is released, automatically at
// the next poll or by the test. A failed transfer leaves noise, as a real one may.
struct Panel final : hal::Display {
    explicit Panel(ui::Geometry size, const ui::StripPool &slots)
        : size_(size), slots_(slots), pixels(std::size_t{size.width} * size.height, 0x1234) {}

    hal::Status present(hal::Request request, hal::DisplayStrip strip,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        CHECK_FALSE(dispatching_);
        CHECK(strip.valid_extent());
        CHECK(strip.x + strip.width <= size_.width);
        CHECK(strip.y + strip.height <= size_.height);
        CHECK(strip.pixels.handle.pool == eyes_pool);
        const auto op = request.operation;
        const auto newest = submitted.empty() ? hal::Operation{} : submitted.back().operation;
        CHECK(op.generation.value > retired.value);
        CHECK(op.generation.value >= newest.generation.value);
        CHECK(op.sequence ==
              (op.generation.value == newest.generation.value ? newest.sequence + 1 : 1));
        if (refuse != hal::Status::ok) {
            return refuse;
        }
        submitted.push_back({op, request.deadline, strip});
        receiver_ = receiver;
        ++busy;
        return hal::Status::ok;
    }
    void cancel(hal::Generation through) noexcept override {
        CHECK_FALSE(dispatching_);
        retired.value = std::max(retired.value, through.value);
    }
    void poll() noexcept override {
        ++polls;
        if (automatic && busy != 0) {
            release(submitted.size() - 1, hal::Status::ok);
        }
    }

    struct Transfer {
        hal::Operation operation{};
        hal::Deadline deadline{};
        hal::DisplayStrip strip{};
    };

    void release(std::size_t index, hal::Status status, std::uint32_t missing = 0) {
        const auto transfer = submitted[index];
        const auto &strip = transfer.strip;
        const auto &slot = slots_[strip.pixels.handle.slot];
        for (std::size_t i = 0; i < std::size_t{strip.width} * strip.height; ++i) {
            const auto at = (strip.y + i / strip.width) * size_.width + strip.x + i % strip.width;
            const auto value = status == hal::Status::ok && missing == 0
                                   ? slot[i]
                                   : static_cast<std::uint16_t>(0xbad0 + i % 7);
            hash += mixed(at, value) - mixed(at, pixels[at]);
            pixels[at] = value;
        }
        --busy;
        dispatching_ = true;
        const hal::BufferCompletion event{{transfer.operation, status},
                                          strip.pixels.handle,
                                          status == hal::Status::ok ? strip.pixels.bytes - missing
                                                                    : 0};
        receiver_.notify(receiver_.context, event);
        dispatching_ = false;
    }

    // A sum over all pixels, so it identifies the whole picture, costs one step per changed
    // pixel and does not depend on how the picture was split into strips.
    static std::uint64_t mixed(std::size_t at, std::uint16_t value) noexcept {
        auto x = (static_cast<std::uint64_t>(at) << 16U | value) + 0x9e3779b97f4a7c15U;
        x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9U;
        x = (x ^ (x >> 27U)) * 0x94d049bb133111ebU;
        return x ^ (x >> 31U);
    }
    static std::uint64_t hash_of(const Picture &all) noexcept {
        std::uint64_t sum = 0;
        for (std::size_t at = 0; at < all.size(); ++at) {
            sum += mixed(at, all[at]);
        }
        return sum;
    }

  private:
    ui::Geometry size_;
    const ui::StripPool &slots_;
    hal::Receiver<hal::BufferCompletion> receiver_{};
    bool dispatching_{};

  public:
    Picture pixels;
    std::uint64_t hash{hash_of(pixels)};
    std::vector<Transfer> submitted;
    hal::Status refuse{hal::Status::ok};
    hal::Generation retired{};
    unsigned busy{};
    unsigned polls{};
    bool automatic{true};
};

struct Rig {
    explicit Rig(ui::Geometry size = reference_size, std::uint32_t seed = 25,
                 const ui::Style &style = {})
        : size(size), panel(size, pool), display(panel, clock, pool, config(size, seed, style)),
          twin(size, seed, style) {}

    static ui::EyesConfig config(ui::Geometry size, std::uint32_t seed,
                                 const ui::Style &style = {}) {
        ui::EyesConfig result{};
        result.size = size;
        result.pool_id = eyes_pool;
        result.seed = seed;
        result.style = style;
        return result;
    }

    void show(const ui::VisibleState &state) {
        REQUIRE(display.show(state) == hal::Status::ok);
        twin.update(state, clock.now());
    }
    void dress(const ui::Style &style) {
        display.dress(style);
        twin.dress(style);
    }
    void sound(std::uint8_t loudness) {
        display.sound(loudness);
        twin.sound(loudness, clock.now());
    }
    // Speech whose loudness changes with every frame.
    void speak() { sound(clock.now().us / 80'000 % 2 == 0 ? 255 : 100); }
    void at(std::uint64_t us) { clock.set(us); }
    // Poll until the current frame is done. The clock stands still.
    void settle() {
        display.poll();
        for (int i = 0; i < 400 && !display.drained(); ++i) {
            display.poll();
        }
        REQUIRE(display.drained());
    }
    // What an independent engine draws for this time.
    Picture expected(std::uint64_t us) const { return picture(twin.scene({us}), size); }

    ui::Geometry size;
    SteppedClock clock;
    ui::StripPool pool{};
    Panel panel;
    ui::EyesDisplay display;
    ui::Eyes twin;
};

// A rig whose transfers wait for the test.
struct HeldRig : Rig {
    explicit HeldRig(ui::Geometry size = reference_size) : Rig(size) { panel.automatic = false; }

    void release(hal::Status status = hal::Status::ok, std::uint32_t missing = 0) {
        panel.release(panel.submitted.size() - 1, status, missing);
    }
    // Finish the frame in progress one strip at a time.
    void drain() {
        for (int i = 0; i < 400 && !display.drained(); ++i) {
            if (panel.busy != 0) {
                release();
            }
            display.poll();
        }
        REQUIRE(display.drained());
    }
};

} // namespace mikrobi::test
#endif
