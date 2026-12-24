// What moves around the classic eyes. Every look has its own signs, so a glance tells the state.
#include "classic.hpp"

#include "motion.hpp"
#include "smooth.hpp"

#include <algorithm>
#include <cstdlib>

namespace mikrobi::ui {
namespace {

constexpr std::uint16_t chalk = 0xef7e;
constexpr std::uint16_t white = 0xffff;
constexpr std::uint16_t amber = 0xfd87;
constexpr std::uint16_t pink = 0xfaf4;
constexpr std::uint16_t sweat = 0x5d5f;
constexpr std::uint16_t tear = 0x865f;
constexpr std::uint16_t juice = 0x9edf;

constexpr int px(int pixels) noexcept { return pixels * 16; }

std::uint16_t dim(std::uint16_t color, int share) noexcept {
    return blend(0, color, static_cast<unsigned>(std::clamp(share, 0, 256) / 8));
}

// Where something is on its way, 0 to 1023, and once more after each period.
int journey(std::uint64_t elapsed, int period, int start = 0) noexcept {
    const auto whole = static_cast<std::uint64_t>(period);
    return static_cast<int>((elapsed % whole * 1024 / whole + static_cast<unsigned>(start)) % 1024);
}
// It appears at the start and fades at the end.
int seen(int way) noexcept {
    return way < 676 ? eased(static_cast<std::uint64_t>(way), 184)
                     : 256 - eased(static_cast<std::uint64_t>(way - 676), 348);
}
int square(int way) noexcept { return way * way / 1024; }

struct Effects {
    Stage &stage;
    std::uint16_t color;
    int brightness;
    std::uint64_t t;

    std::uint16_t lit(std::uint16_t tint, int share = 256) const noexcept {
        return dim(tint, share * brightness / 256);
    }

    // Exclamation marks: a stem and a dot each.
    Stage::Form stem(int x, int y, int share) const noexcept {
        return {Kind::eye, x, y - px(9), px(6), px(22), lit(amber, share), px(3)};
    }
    Stage::Form dot(int x, int y, int share) const noexcept {
        return {Kind::eye, x, y + px(9), px(6), px(6), lit(amber, share), px(3)};
    }
    void attention() const noexcept {
        const int share = 256 - eased(t < 640 ? 0 : t - 640, 340);
        if (share > 0) {
            const int y = -px(36) - px(4) * startle(t) / 256;
            stage.across(stem(0, y, share));
            stage.across(dot(0, y, share));
        }
    }
    void shock() const noexcept {
        for (const int x : {-px(7), px(7)}) {
            stage.margin(right_side, stem(x, -px(12), 256));
            stage.margin(right_side, dot(x, -px(12), 256));
        }
    }

    // Two bows at each ear that swell like a sound.
    void ears() const noexcept {
        for (int i = 0; i < 2; ++i) {
            const int first = std::abs(sine(journey(t, 1185) + 310 * i));
            const int second = std::abs(sine(journey(t, 2992) + 163 * i));
            const int level = 90 + 166 * first / 1024 * second / 1024;
            const int radius = px(12 + 11 * i);
            const int bulge = radius * (38 + level * 40 / 256) / 256;
            const int height = 2 * radius * (134 + level * 50 / 256) / 256;
            const int x = px(-9 + 11 * i) - bulge / 2;
            const auto tint = lit(color, (i == 0 ? 205 : 128) * (115 + level * 141 / 256) / 256);
            stage.margin(right_side, {Kind::ear, x, 0, bulge, height, tint, 72});
            stage.margin(left_side, {Kind::ear, -x, 0, -bulge, height, tint, 72});
        }
    }

    void thinking_dots() const noexcept {
        for (int i = 0; i < 3; ++i) {
            const int up = std::max(0, sine(journey(t, 1047) - 147 * i));
            stage.face(mark, {Kind::eye, px(18) * (i - 1), px(86) - px(8) * up / 1024 * up / 1024,
                              px(10), px(10), lit(color, 218), px(5)});
        }
    }
    void waiting_dots() const noexcept {
        for (int i = 0; i < 3; ++i) {
            const int up = pulse(journey(t, 1389, 1024 - 143 * i), 0, 215, 492);
            stage.face(mark, {Kind::eye, px(12) * (i - 1), px(82) - px(5) * up / 256, px(6), px(6),
                              lit(color, 123 + 133 * up / 256), px(3)});
        }
    }

    // Three letters on their way up, each a third behind the one before.
    void snore(bool beside) const noexcept {
        for (int i = 0; i < 3; ++i) {
            const int way = journey(t, 2564, 341 * i);
            const int size = px(6) + px(8) * way / 1024;
            const int turn = -34 + 26 * sine(way) / 1024;
            const auto tint = lit(chalk, seen(way) * 218 / 256);
            const int swing = sine(way) / 16; // 4 pixels.
            const Stage::Form letter{Kind::zed, 0, 0, size, size, tint, size * 66 / 256, turn};
            auto at = letter;
            at.y = px(-10) - px(44) * way / 1024;
            if (beside) {
                at.x = px(-7) + px(13) * way / 1024 + swing / 2;
                at.y += px(14);
                stage.margin(right_side, at);
            } else {
                at.x = px(66) + px(36) * way / 1024 + swing;
                stage.face(right_eye, at);
            }
        }
    }

    void question() const noexcept {
        const int y = -px(17) + sine(journey(t, 2094)) * px(3) / 1024;
        stage.margin(right_side, {Kind::hook, 0, y - px(5), px(14), px(20), lit(chalk), px(4)});
        stage.margin(right_side, {Kind::eye, 0, y + px(12), px(4), px(4), lit(chalk), px(2)});
    }

    void sweat_drops() const noexcept {
        for (const int side : {-1, 1}) {
            const int way = journey(t, 741, side > 0 ? 512 : 0);
            const int size = px(5) + px(3) * way / 1024;
            const int turn = side * (341 - 299 * way / 1024);
            stage.face(side > 0 ? right_eye : left_eye,
                       {Kind::drop, side * (px(84) + px(20) * way / 1024),
                        px(-4) - px(46) * way / 1024 + px(62) * square(way) / 1024, size,
                        size * 19 / 10, lit(sweat, seen(way)), 0, turn});
        }
    }
    void tears() const noexcept {
        for (const int side : {-1, 1}) {
            for (int i = 0; i < 2; ++i) {
                const int way = journey(t, 1220, 512 * i + (side > 0 ? 256 : 0));
                const int size = px(4) + px(3) * std::min(way, 328) / 328;
                stage.face(side > 0 ? right_eye : left_eye,
                           {Kind::drop, side * (px(81) + sine(way / 2) * px(3) / 1024),
                            px(30) + px(27) * square(way) / 1024, size, size * 19 / 10,
                            lit(tear, seen(way))});
            }
        }
    }
    void drool() const noexcept {
        const int way = journey(t, 1667);
        const int size = px(4) + px(4) * std::min(way, 369) / 369;
        stage.face(mark, {Kind::drop, px(50), px(72) + px(16) * square(way) / 1024, size,
                          size * 19 / 10, lit(juice, seen(way))});
    }

    void heart(Region region, int x, int y, int size, std::uint16_t tint, int turn) const noexcept {
        stage.margin(region, {Kind::heart, x, y, size, size * 218 / 256, tint, 0, turn});
    }
    void rising_hearts() const noexcept {
        for (const int side : {-1, 1}) {
            const int way = journey(t, 1818, side > 0 ? 512 : 0);
            const int sway = sine(way * 163 / 128);
            heart(side > 0 ? right_side : left_side, sway * px(3) / 1024,
                  px(76) - px(100) * way / 1024, px(10) + px(9) * way / 1024,
                  lit(color, seen(way) * 225 / 256), 45 * sway / 1024);
        }
    }
    void kiss() const noexcept {
        const int way = journey(t, 1818);
        const int size = px(10) + px(17) * eased(static_cast<std::uint64_t>(way), 819) / 256;
        heart(right_side, sine(way) * px(2) / 1024, px(74) - px(96) * way / 1024, size,
              lit(pink, sine(way / 2) / 4), 0);
    }

    void blush() const noexcept {
        for (const int side : {-1, 1}) {
            stage.face(side > 0 ? right_eye : left_eye, {Kind::eye, side * px(62) - px(6), px(52),
                                                         px(40), px(16), lit(pink, 128), px(8)});
        }
    }
    void sparkle() const noexcept {
        const int way = journey(t, 1266);
        const int size = px(8) + px(16) * pulse(way, 0, 287, 881) / 256;
        stage.face(right_eye,
                   {Kind::star, px(98) + px(4) * way / 1024, px(-30) - px(20) * way / 1024, size,
                    size, lit(white, seen(way)), 0, way / 2});
    }
    void glint() const noexcept {
        const int way = journey(t, 2222);
        const int x = px(-104) + px(208) * eased(static_cast<std::uint64_t>(way), 1024) / 256;
        stage.across({Kind::star, x, px(-12), px(20), px(20), lit(white, seen(way) * 243 / 256), 0,
                      way / 2});
    }
};

} // namespace

Stage::Stage(Scene &scene, const Layout &layout) noexcept
    : scene_(scene), layout_(layout), unit_(std::min(layout.regions[left_eye].width * 256 / 114,
                                                     layout.regions[left_eye].height * 256 / 128)) {
}

void Stage::face(Region region, const Form &form) noexcept {
    const auto &eye = layout_.regions[left_eye];
    put(region, 8 * layout_.screen.width + form.x * unit_ / 256,
        16 * eye.y + 8 * eye.height + form.y * unit_ / 256, form);
}

void Stage::margin(Region region, const Form &form) noexcept {
    const auto &eye = layout_.regions[left_eye];
    const auto &area = layout_.regions[region];
    put(region, 16 * area.x + 8 * area.width + form.x * unit_ / 256,
        16 * eye.y + 8 * eye.height + form.y * unit_ / 256, form);
}

// The box is as small as the turned form allows. Positions are rounded to a quarter of a pixel, so
// a slow motion does not repaint the eyes in every frame.
void Stage::put(Region region, int x, int y, const Form &form) noexcept {
    auto &shapes = scene_[region].shapes;
    auto *const free = std::find_if(shapes.begin(), shapes.end(),
                                    [](const Shape &shape) { return shape.kind == Kind::none; });
    if (free == shapes.end() || form.color == 0) {
        return;
    }
    const auto sized = [this](int length) {
        return static_cast<std::int16_t>(length * unit_ / 256);
    };
    const auto even = [](int length) { return static_cast<std::int16_t>(length / 4 * 4); };
    x = x / 4 * 4;
    y = y / 4 * 4;
    Fine fine{};
    fine.width = even(sized(form.width));
    fine.height = even(sized(form.height));
    fine.radius = sized(form.radius);
    fine.turn = static_cast<std::int16_t>(form.turn);
    fine.upper = even(sized(form.upper));
    fine.tilt = even(sized(form.tilt));
    fine.lower = even(sized(form.lower));

    const int stroke = form.kind >= Kind::spiral ? fine.radius / 2 : 0;
    const int across = std::abs(fine.width) / 2 + stroke;
    const int down = std::abs(fine.height) / 2 + stroke;
    const int cos = std::abs(cosine(form.turn));
    const int sin = std::abs(sine(form.turn));
    const int wide = form.turn == 0 ? across : (across * cos + down * sin) / 1024;
    const int high = form.turn == 0 ? down : (across * sin + down * cos) / 1024;
    const auto &area = layout_.regions[region];
    // Half a pixel for the soft edge, and rounded away from the center.
    const int left = std::max(area.x, (x - wide - 8) / 16);
    const int top = std::max(area.y, (y - high - 8) / 16);
    const int right = std::min(area.x + area.width, (x + wide + 24) / 16);
    const int bottom = std::min(area.y + area.height, (y + high + 24) / 16);
    if (left >= right || top >= bottom) {
        return;
    }
    fine.x = static_cast<std::int16_t>(x - 16 * left);
    fine.y = static_cast<std::int16_t>(y - 16 * top);
    *free = {form.kind, {left, top, right - left, bottom - top}, 0, 0, 0, form.color, fine};
}

void draw_effects(Stage &stage, std::size_t look, std::uint16_t color, int brightness,
                  std::uint64_t elapsed) noexcept {
    const Effects effects{stage, color, brightness, elapsed};
    switch (look) {
    case look_of(Activity::attention):
        return effects.attention();
    case look_of(Activity::listening):
        return effects.ears();
    case look_of(Activity::thinking):
        return effects.thinking_dots();
    case look_of(Activity::buffering):
        return effects.waiting_dots();
    case look_of(Activity::sleeping):
        return effects.snore(false);
    case look_of(Emotion::funny):
        return effects.sweat_drops();
    case look_of(Emotion::crying):
        return effects.tears();
    case look_of(Emotion::loving):
        return effects.rising_hearts();
    case look_of(Emotion::embarrassed):
        return effects.blush();
    case look_of(Emotion::shocked):
        return effects.shock();
    case look_of(Emotion::winking):
        return effects.sparkle();
    case look_of(Emotion::cool):
        return effects.glint();
    case look_of(Emotion::delicious):
        return effects.drool();
    case look_of(Emotion::kissy):
        return effects.kiss();
    case look_of(Emotion::sleepy):
        return effects.snore(true);
    case look_of(Emotion::confused):
        return effects.question();
    default:
        return;
    }
}

} // namespace mikrobi::ui
