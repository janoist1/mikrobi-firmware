// Poses and motions of the classic eyes.
#include "mikrobi/ui/classic_eyes.hpp"

#include "classic.hpp"
#include "motion.hpp"
#include "smooth.hpp"

#include <algorithm>
#include <cstdlib>

namespace mikrobi::ui {
namespace {

constexpr int eye_distance = 62 * 16; // From the middle of the face.
constexpr std::uint64_t change_ms = 300;
constexpr std::uint64_t meet_ms = 110; // Two different forms meet at a closed lid.

// An open eye, and how a look differs from it. Pixels, percent and degrees.
struct Rest {
    ClassicEye eye{Kind::eye, 68 * 16, 92 * 16, 22 * 16};

    constexpr Rest size(int width, int height, int radius = 22) const {
        auto to = *this;
        to.eye.width = width * 16;
        to.eye.height = height * 16;
        to.eye.radius = radius * 16;
        return to;
    }
    constexpr Rest at(int x, int y) const {
        auto to = *this;
        to.eye.x = x * 16;
        to.eye.y = y * 16;
        return to;
    }
    constexpr Rest lids(int upper, int lower, int slant = 0) const {
        auto to = *this;
        to.eye.upper = upper * 256 / 100;
        to.eye.lower = lower * 256 / 100;
        to.eye.slant = slant * 256 / 100;
        return to;
    }
    constexpr Rest turned(int degrees) const {
        auto to = *this;
        to.eye.turn = degrees * 1024 / 360;
        return to;
    }
    constexpr Rest dull() const {
        auto to = *this;
        to.eye.shine = 0;
        return to;
    }
    // Drawn with a stroke of this width, or solid without one.
    constexpr Rest as(Kind form, int width, int height, int stroke = 0) const {
        auto to = size(width, height, stroke);
        to.eye.form = form;
        return to;
    }
};

struct Look {
    Rest left, right;
    std::uint16_t reopen_ms{}; // After a blink. Zero never blinks.
    bool glances{};

    constexpr Look(Rest both, std::uint16_t reopen, bool glance = false)
        : left(both), right(both), reopen_ms(reopen), glances(glance) {}
    constexpr Look(Rest one, Rest other, std::uint16_t reopen, bool glance = false)
        : left(one), right(other), reopen_ms(reopen), glances(glance) {}
};

constexpr Rest open{};
constexpr Rest laugh = open.as(Kind::arch, 62, 30, 12);
constexpr Rest glance_up = open.at(10, -12).lids(8, 0);

constexpr std::array<Look, classic_looks> looks{{
    {open, 120, true},                                               // neutral
    {open, 120},                                                     // attention
    {open.size(74, 102, 26).at(0, -5).turned(6),                     //
     open.size(74, 102, 26).at(0, 5).turned(6), 120},                // listening
    {glance_up, glance_up.lids(28, 0, 14), 120},                     // thinking
    {open.size(30, 30, 15).dull(), 0},                               // buffering
    {open.lids(0, 16), 120, true},                                   // speaking
    {open.as(Kind::arch, 56, -14, 8).at(0, 10), 0},                  // sleeping
    {open.as(Kind::spiral, 62, 62, 6), 0},                           // error
    {open, 120, true},                                               // neutral
    {open.at(0, -1).lids(0, 40), 120, true},                         // happy
    {laugh, 0},                                                      // laughing
    {open.as(Kind::chevron, 34, 44, 11),                             //
     open.as(Kind::chevron, -34, 44, 11), 0},                        // funny
    {open.size(68, 86).at(0, 12).lids(12, 0, -40), 155},             // sad
    {open.size(74, 84).lids(16, 0, 55), 120},                        // angry
    {open.size(68, 80).at(0, -10).lids(17, 0, -44), 120},            // crying
    {open.as(Kind::heart, 82, 70), 0},                               // loving
    {open.at(-8, 6).lids(0, 34), 120},                               // embarrassed
    {open.size(84, 84, 42).at(0, -4), 120},                          // surprised
    {open.size(92, 100, 46).at(0, 4), 0},                            // shocked
    {glance_up, glance_up.lids(28, 0, 14), 120},                     // thinking
    {open, open.as(Kind::arch, 60, 26, 11), 120, true},              // winking
    {open.size(82, 46, 12).at(0, -4).lids(0, 0, 14).dull(), 120},    // cool
    {open.at(0, 6).lids(40, 24), 120, true},                         // relaxed
    {open.as(Kind::arch, 58, 28, 11), 0},                            // delicious
    {open.as(Kind::arch, 58, 26, 11), open, 120, true},              // kissy
    {open.at(12, 0).lids(46, 0, -6),                                 //
     open.at(12, 0).lids(38, 0, -6), 120},                           // confident
    {open.at(0, 5).lids(51, 0, -14), 210},                           // sleepy
    {open.size(84, 84, 42), open.as(Kind::chevron, -34, 42, 10), 0}, // silly
    {open.size(58, 72).at(0, 10).lids(22, 0, 25),                    //
     open.size(68, 100).at(0, -4), 120},                             // confused
}};

// A swing around the middle, by `far` to both sides.
int swing(std::uint64_t elapsed, std::uint64_t period, int far) noexcept {
    return far * sine(static_cast<int>(elapsed % period * 1024 / period)) / 1024;
}
// Up from the ground and down again, once per period, 0 to `high`.
int hop(std::uint64_t elapsed, std::uint64_t period, int high) noexcept {
    return high * (1024 - cosine(static_cast<int>(elapsed % period * 1024 / period))) / 2048;
}
// Trembling, where every frame goes to the other side.
int tremble(std::uint64_t elapsed, int far) noexcept { return elapsed % 160 < 80 ? far : -far; }

constexpr int px(int pixels) noexcept { return pixels * 16; }

// How an activity or an emotion moves. Faster motions of the first firmware, which drew 30 frames
// in a second, are slowed down to at least four frames for each round.
void move(std::size_t look, std::uint64_t t, bool right, ClassicEye &eye) noexcept {
    switch (look) {
    case look_of(Activity::attention): {
        const int up = startle(t);
        eye.scale += 26 * up / 256;
        eye.height += px(6) * up / 256;
        eye.y -= px(6) * up / 256;
        break;
    }
    case look_of(Activity::listening):
        eye.scale += swing(t, 2094, 5);
        break;
    case look_of(Activity::thinking):
    case look_of(Emotion::thinking):
        eye.x += swing(t, 5236, px(6));
        break;
    case look_of(Activity::buffering):
        eye.x += swing(t, 2856, px(28));
        eye.y -= swing(t + 357, 1428, px(3));
        break;
    case look_of(Activity::sleeping):
        eye.y += swing(t, 4488, px(3));
        break;
    case look_of(Activity::error):
        eye.y += swing(t, 3142, px(4));
        eye.turn += static_cast<int>(t % 1257 * 1024 / 1257) + (right ? 512 : 0);
        break;
    case look_of(Emotion::happy):
        eye.lower += swing(t, 1257, 10);
        eye.y -= hop(t, 1047, px(6));
        eye.scale += swing(t, 1047, 6);
        break;
    case look_of(Emotion::laughing):
        eye.height += swing(t, 400, px(3));
        eye.y -= hop(t, 400, px(7));
        break;
    case look_of(Emotion::funny):
        eye.x += swing(t, 400, px(2));
        eye.y -= hop(t, 400, px(4));
        break;
    case look_of(Emotion::sad):
        eye.y += swing(t, 5236, px(3) / 2);
        break;
    case look_of(Emotion::angry):
        eye.x += t % 2200 < 480 ? tremble(t, px(2)) : 0;
        break;
    case look_of(Emotion::crying):
        eye.y -= hop(t, 1257, px(3));
        break;
    case look_of(Emotion::loving): {
        const int at = static_cast<int>(t % 1149);
        const int beat = pulse(at, 0, 126, 322) + pulse(at, 276, 402, 655) * 156 / 256;
        eye.width += px(11) * beat / 256;
        eye.height += px(9) * beat / 256;
        eye.y -= px(3) * beat / 256;
        break;
    }
    case look_of(Emotion::embarrassed):
        eye.x += swing(t, 4189, px(2));
        break;
    case look_of(Emotion::surprised):
        eye.scale += 36 * startle(t) / 256;
        eye.y -= px(10) * startle(t) / 256;
        break;
    case look_of(Emotion::shocked):
        eye.scale += 18 * startle(t) / 256;
        eye.x += tremble(t, px(3) / 2);
        eye.y -= px(7) * startle(t) / 256;
        break;
    case look_of(Emotion::winking):
        eye.height += right ? swing(t, 1571, px(3)) : 0;
        break;
    case look_of(Emotion::relaxed):
        eye.scale += swing(t, 4488, 8);
        break;
    case look_of(Emotion::delicious):
        eye.y -= hop(t, 785, px(4));
        break;
    case look_of(Emotion::sleepy): {
        const int nod = pulse(static_cast<int>(t % 4200), 1000, 2850, 3420);
        eye.upper += 69 * nod / 256;
        eye.y += px(7) * nod / 256;
        break;
    }
    case look_of(Emotion::silly):
        eye.turn += swing(t, 1795, 17);
        break;
    case look_of(Emotion::confused):
        eye.x += swing(t, 3142, px(6));
        break;
    default:
        break;
    }
}

// One blink in each window, sometimes two, and never in the first second of an activity. The lid
// stays down long enough for a frame. 0 is open, 256 closed.
int blink(std::uint32_t seed, std::uint64_t elapsed, int reopen) noexcept {
    constexpr std::uint64_t window = 4200;
    const auto chance = noise(seed, elapsed / window);
    const auto start = static_cast<int>(1000 + chance % 2500);
    const int again = (chance >> 16U) % 100 < 22 ? 330 : 0;
    const int at = static_cast<int>(elapsed % window) - start;
    const auto lid = [reopen](int since) {
        if (since < 110) {
            return since <= 0 ? 0 : eased(static_cast<std::uint64_t>(since), 70);
        }
        return 256 -
               eased(static_cast<std::uint64_t>(since - 110), static_cast<std::uint64_t>(reopen));
    };
    return std::max(lid(at), again != 0 && at > again ? lid(at - again) : 0);
}

struct Gaze {
    int x, y;
};
// A look to somewhere, or back to the middle.
Gaze glance(std::uint32_t seed, std::uint64_t elapsed) noexcept {
    constexpr std::uint64_t window = 2600;
    const auto target = [seed](std::uint64_t index) -> Gaze {
        const auto chance = noise(~seed, index);
        if (index == 0 || chance % 100 < 35) {
            return {0, 0};
        }
        return {static_cast<int>(chance / 128 % 513) - 256,
                static_cast<int>(chance / 65536 % 257) - 128};
    };
    // Not on the beat: each one starts at its own time within the window.
    const auto index = elapsed / window;
    const auto late = noise(seed + 1, index) % 1400;
    const auto from = target(index == 0 ? 0 : index - 1);
    const auto to = target(index);
    const auto since = elapsed % window;
    const int share = since < late ? 0 : eased(since - late, 240);
    return {mix(from.x, to.x, share), mix(from.y, to.y, share)};
}

ClassicEye between(const ClassicEye &a, const ClassicEye &b, int share) noexcept {
    return {b.form,
            mix(a.width, b.width, share),
            mix(a.height, b.height, share),
            mix(a.radius, b.radius, share),
            mix(a.x, b.x, share),
            mix(a.y, b.y, share),
            mix(a.upper, b.upper, share),
            mix(a.lower, b.lower, share),
            mix(a.slant, b.slant, share),
            mix(a.turn, b.turn, share),
            mix(a.scale, b.scale, share),
            mix(a.shine, b.shine, share),
            mix(a.closed, b.closed, share)};
}

// Out of the picture before. An eye that turns into another form closes for it.
ClassicEye changed(const ClassicEye &from, const ClassicEye &to, std::uint64_t elapsed) noexcept {
    if (elapsed >= change_ms) {
        return to;
    }
    const int left = 256 - static_cast<int>(elapsed * 256 / change_ms);
    const int share = 256 - left * left / 256 * left / 256;
    if (from.form == to.form) {
        return between(from, to, share);
    }
    auto result = elapsed < meet_ms ? from : to;
    result.x = mix(from.x, to.x, share);
    result.y = mix(from.y, to.y, share);
    result.closed = std::max(result.closed, pulse(static_cast<int>(elapsed), 0, 110, 300));
    return result;
}

constexpr std::uint16_t white = 0xffff;

void draw_eye(Stage &stage, const ClassicEye &eye, bool right, std::uint16_t color) noexcept {
    const int side = right ? 1 : -1;
    const auto region = right ? right_eye : left_eye;
    const int shut = eye.closed;
    const int apart = 256 - shut;
    const int width = eye.width * eye.scale / 256 * (256 - shut / 13) / 256;
    const int full = eye.height * eye.scale / 256;
    const int x = side * eye_distance + eye.x;
    // It closes where the lids meet, along the slant of the upper one.
    const int y = eye.y + full * (eye.upper - eye.lower) / 512 * shut / 256;
    const int turn = eye.turn - side * 91 * eye.slant / 256 * shut / 256;
    if (eye.form != Kind::eye) {
        const int line = shut > 224 ? 256 : 0;
        if (line == 0) {
            stage.face(region, {eye.form, x, y, width, full * apart / 256, color,
                                mix(eye.radius, px(5), shut), turn});
        } else {
            stage.face(region, {Kind::eye, x, y, std::abs(width), px(5), color, px(5) / 2, 0});
        }
        return;
    }
    const int height = mix(full, px(5), shut);
    const int upper = full * eye.upper / 256 * apart / 256;
    const int lower = full * eye.lower / 256 * apart / 256;
    const int tilt = side * full * eye.slant / 256 * apart / 512;
    const int radius = eye.radius * eye.scale / 256;
    stage.face(region, {Kind::eye, x, y, width, height, color, radius, turn, upper, tilt, lower});

    const int gap = height - upper - lower;
    const auto grown = [](int size, int from) { // From nothing to all of it at 36 pixels.
        const int at = std::clamp(size - px(from), 0, px(36 - from));
        return eased(static_cast<std::uint64_t>(at), static_cast<std::uint64_t>(px(36 - from)));
    };
    const int spark = std::min(width, gap) * 54 / 256 * eye.shine / 256 * grown(gap, 14) / 256 *
                      grown(width, 16) / 256;
    if (spark >= px(2)) {
        const int across = -width * 49 / 256;
        const int down = upper - height / 2 + tilt * 97 / 256 + gap * 72 / 256;
        stage.face(region, {Kind::eye, x + (across * cosine(turn) - down * sine(turn)) / 1024,
                            y + (across * sine(turn) + down * cosine(turn)) / 1024, spark, spark,
                            blend(color, white, 28), spark / 2});
    }
}

} // namespace

int pulse(int at, int from, int peak, int end) noexcept {
    if (at <= from || at >= end) {
        return 0;
    }
    return at < peak ? eased(static_cast<std::uint64_t>(at - from),
                             static_cast<std::uint64_t>(peak - from))
                     : 256 - eased(static_cast<std::uint64_t>(at - peak),
                                   static_cast<std::uint64_t>(end - peak));
}

int startle(std::uint64_t elapsed) noexcept {
    const int at = static_cast<int>(std::min<std::uint64_t>(elapsed, 1000));
    return (pulse(at, 90, 235, 490) * 256 - pulse(at, 0, 75, 150) * 141 -
            pulse(at, 410, 520, 700) * 38) /
           256;
}

ClassicEyes::ClassicEyes(std::uint32_t seed) noexcept
    : seed_(seed), from_{looks[0].left.eye, looks[0].right.eye} {}

void ClassicEyes::update(Activity activity, Emotion emotion, hal::MonotonicTime now) noexcept {
    const bool expressive = activity == Activity::neutral || activity == Activity::speaking;
    const auto look =
        expressive && emotion != Emotion::neutral ? look_of(emotion) : look_of(activity);
    if (look != look_ || activity != activity_) {
        from_ = eyes(now);
        look_since_ = now;
    }
    if (activity != activity_) {
        activity_since_ = now;
    }
    look_ = static_cast<std::uint8_t>(look);
    activity_ = activity;
}

ClassicEyes::Pair ClassicEyes::eyes(hal::MonotonicTime now) const noexcept {
    const auto &look = looks[look_];
    const auto active = elapsed_ms(activity_since_, now);
    const auto elapsed = elapsed_ms(look_since_, now);
    const auto gaze = look.glances ? glance(seed_, active) : Gaze{0, 0};
    const int lid = look.reopen_ms != 0 ? blink(seed_, active, look.reopen_ms) : 0;
    Pair result{look.left.eye, look.right.eye};
    for (const bool right : {false, true}) {
        auto &eye = result[right ? 1 : 0];
        move(look_, elapsed, right, eye);
        eye.x += gaze.x;
        eye.y += gaze.y;
        eye.scale += std::max(0, right ? gaze.x : -gaze.x) * 10 / 256; // The nearer one grows.
        eye.closed = eye.form == Kind::eye ? lid : 0;
        eye = changed(from_[right ? 1 : 0], eye, elapsed);
    }
    return result;
}

void ClassicEyes::draw(Scene &scene, const Layout &layout, std::uint16_t color, int voice,
                       hal::MonotonicTime now) const noexcept {
    Stage stage(scene, layout);
    auto pair = eyes(now);
    for (const bool right : {false, true}) {
        auto &eye = pair[right ? 1 : 0];
        eye.y -= px(3 * voice / 255);
        draw_eye(stage, eye, right, color);
    }
    const auto elapsed = elapsed_ms(look_since_, now);
    draw_effects(stage, look_, color, 128 + eased(elapsed, 240) / 2, elapsed);
}

} // namespace mikrobi::ui
