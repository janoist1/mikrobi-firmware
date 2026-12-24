// The eyes of FW-025: one rounded shape per eye, and the state is told below them.
#include "mikrobi/ui/modern_eyes.hpp"

#include "motion.hpp"
#include "shapes.hpp"

#include <algorithm>

namespace mikrobi::ui {
namespace {

constexpr std::uint16_t shade = 0x2145;
constexpr std::uint16_t white = 0xffff;

constexpr std::uint64_t ease_ms = 240;

//                                  width height radius gaze lid slant cheek skew
constexpr std::array<Pose, 10> emotions{{
    {150, 200, 190, 0, 0, 0, 0, 0, 0},      // neutral
    {165, 160, 256, 0, -20, 0, 0, 110, 0},  // happy
    {185, 130, 256, 0, 30, 0, 0, 160, 0},   // laughing
    {145, 165, 200, 0, 90, 50, -50, 0, 0},  // sad
    {160, 160, 130, 0, 20, 60, 60, 0, 0},   // angry
    {180, 245, 256, 0, 0, 0, 0, 0, 0},      // surprised
    {175, 185, 256, 0, -40, 0, 0, 60, 0},   // loving
    {155, 185, 220, 0, 0, 0, 0, 30, 225},   // winking
    {145, 190, 190, 90, -60, 0, 0, 0, 110}, // confused
    {165, 140, 200, 0, 40, 90, 0, 0, 0},    // relaxed
}};

// Indexed by emotion. The pose that comes closest.
constexpr std::array<std::uint8_t, emotion_count> closest{
    0, 1, 2, 2, 3, 4, 3, 6, 3, 5, 5, 8, 7, 9, 9, 1, 6, 9, 9, 2, 8,
};

// Indexed by activity. Neutral and speaking take the emotion instead.
constexpr std::array<Pose, 8> activities{{
    emotions[0],
    {185, 245, 220, 0, -30, 0, 0, 0, 0},   // attention
    {170, 225, 200, 0, 0, 0, 0, 0, 0},     // listening
    {150, 170, 190, 0, -160, 40, 0, 0, 0}, // thinking
    {150, 170, 190, 0, 0, 80, 0, 0, 0},    // buffering
    emotions[0],
    {190, 0, 256, 0, 90, 0, 0, 0, 0},      // sleeping
    {150, 170, 160, 0, 60, 70, -60, 0, 0}, // error
}};

const Pose &pose_of(Activity activity, Emotion emotion) noexcept {
    if (activity == Activity::neutral || activity == Activity::speaking) {
        return emotions[closest[static_cast<std::size_t>(emotion)]];
    }
    return activities[static_cast<std::size_t>(activity)];
}

Pose between(const Pose &a, const Pose &b, int share) noexcept {
    return {mix(a.width, b.width, share),   mix(a.height, b.height, share),
            mix(a.radius, b.radius, share), mix(a.gaze_x, b.gaze_x, share),
            mix(a.gaze_y, b.gaze_y, share), mix(a.lid, b.lid, share),
            mix(a.slant, b.slant, share),   mix(a.cheek, b.cheek, share),
            mix(a.skew, b.skew, share)};
}

// One blink per window, never in the first second after a change. 0 is open, 256 closed.
int blink(std::uint32_t seed, std::uint64_t elapsed) noexcept {
    constexpr std::uint64_t window = 4200;
    const auto start = 1000 + noise(seed, elapsed / window) % 2800;
    const auto phase = elapsed % window;
    if (phase < start || phase >= start + 240) {
        return 0;
    }
    return std::min(256, 2 * wave(phase - start, 240));
}

// A short glance to a random side, or back to the center.
int glance(std::uint32_t seed, std::uint64_t elapsed) noexcept {
    constexpr std::uint64_t window = 2600;
    const auto target = [seed](std::uint64_t index) {
        return index == 0 ? 0 : (static_cast<int>(noise(~seed, index) % 4) - 1) % 2 * 120;
    };
    const auto index = elapsed / window;
    return mix(target(index == 0 ? 0 : index - 1), target(index), eased(elapsed % window, 200));
}

} // namespace

void ModernEyes::update(Activity activity, Emotion emotion, hal::MonotonicTime now) noexcept {
    if (&pose_of(activity, emotion) != &pose_of(activity_, emotion_)) {
        from_ = pose(now);
        pose_since_ = now;
    }
    if (activity != activity_) {
        activity_since_ = now;
    }
    activity_ = activity;
    emotion_ = emotion;
}

void ModernEyes::draw(Scene &scene, const Layout &layout, std::uint16_t color,
                      hal::MonotonicTime now) const noexcept {
    const auto face = animated(now);
    const int thin = 2 * layout.text_scale;
    draw_eye(scene[left_eye], layout.regions[left_eye], face, false, thin, color);
    draw_eye(scene[right_eye], layout.regions[right_eye], face, true, thin, color);
    draw_mark(scene[mark], layout, color, elapsed_ms(activity_since_, now));
}

Pose ModernEyes::pose(hal::MonotonicTime now) const noexcept {
    return between(from_, pose_of(activity_, emotion_),
                   eased(elapsed_ms(pose_since_, now), ease_ms));
}

Pose ModernEyes::animated(hal::MonotonicTime now) const noexcept {
    auto result = pose(now);
    const auto elapsed = elapsed_ms(activity_since_, now);
    switch (activity_) {
    case Activity::sleeping:
        result.gaze_y += wave(elapsed, 4800) / 4; // Slow breathing.
        return result;
    case Activity::thinking:
        result.gaze_x += wave(elapsed + 600, 2400) - 128;
        break;
    case Activity::neutral:
        result.gaze_x += glance(seed_, elapsed);
        break;
    case Activity::speaking:
        result.gaze_x += glance(seed_, elapsed) / 3;
        break;
    case Activity::attention:
    case Activity::listening:
    case Activity::buffering:
    case Activity::error:
        break;
    }
    result.height = mix(result.height, 0, blink(seed_, elapsed));
    return result;
}

void ModernEyes::draw_eye(Layer &layer, Rect region, const Pose &face, bool right, int least,
                          std::uint16_t color) noexcept {
    const int thin = std::min(region.height, least);
    const int width = std::max(1, region.width * std::clamp(face.width, 0, 256) / 256);
    const int open = right ? mix(face.height, 0, std::clamp(face.skew, 0, 256)) : face.height;
    const int height = std::max(thin, region.height * std::clamp(open, 0, 256) / 256);
    const int slack_x = region.width - width;
    const int slack_y = region.height - height;
    const Rect body{region.x + slack_x * (256 + std::clamp(face.gaze_x, -256, 256)) / 512,
                    region.y + slack_y * (256 + std::clamp(face.gaze_y, -256, 256)) / 512, width,
                    height};
    const int radius = std::min(width, height) * std::clamp(face.radius, 0, 256) / 512;
    layer.shapes[0] = {Kind::rounded, body, radius, 0, 0, color};
    if (height < 4 * thin) {
        return; // Closed or nearly so: a plain line.
    }
    const int inner = height * std::clamp(face.lid + face.slant, 0, 256) / 256;
    const int outer = height * std::clamp(face.lid - face.slant, 0, 256) / 256;
    if (std::max(inner, outer) > 0) {
        layer.shapes[1] = {Kind::lid,
                           {body.x, body.y, width, std::max(inner, outer)},
                           0,
                           right ? inner : outer,
                           right ? outer : inner,
                           0};
    }
    const int cheek = height * std::clamp(face.cheek, 0, 256) / 256;
    if (cheek > 0) {
        const Rect low{body.x, body.y + height - cheek, width, cheek};
        layer.shapes[2] = {Kind::dome, low, width / 2, 0, 0, 0};
    }
    // The highlight sits in the visible part, or nowhere.
    const int spark = std::max(1, std::min(width, height) / 5);
    const int spark_y = std::max(inner, outer) + height / 7;
    if (spark_y + spark <= height - cheek) {
        layer.shapes[3] = pill({body.x + width / 5, body.y + spark_y, spark, spark}, white);
    }
}

void ModernEyes::draw_mark(Layer &layer, const Layout &layout, std::uint16_t tint,
                           std::uint64_t elapsed) const noexcept {
    const auto area = layout.regions[mark];
    const int unit = std::max(1, std::min(area.height / 4, area.width / 16));
    auto &shapes = layer.shapes;
    switch (activity_) {
    case Activity::neutral:
        break;
    case Activity::attention:
        shapes[0] = pill(centered(area, 12 * unit, unit), tint);
        break;
    case Activity::listening:
        for (int i = 0; i < 5; ++i) {
            const auto shift = static_cast<std::uint64_t>(i) * 260;
            const int height = unit + (area.height - unit) * wave(elapsed + shift, 960) / 256;
            auto box = centered(area, unit, height);
            box.x += 2 * (i - 2) * unit;
            shapes[static_cast<std::size_t>(i)] = pill(box, tint);
        }
        break;
    case Activity::thinking:
        for (int i = 0; i < 3; ++i) {
            const bool lit = static_cast<int>(elapsed / 320 % 3) == i;
            auto box = centered(area, 2 * unit, 2 * unit);
            box.x += 4 * (i - 1) * unit;
            shapes[static_cast<std::size_t>(i)] = pill(box, lit ? tint : shade);
        }
        break;
    case Activity::buffering: {
        const auto track = centered(area, 14 * unit, unit);
        auto runner = track;
        runner.width = 4 * unit;
        runner.x += 10 * unit * wave(elapsed, 1600) / 256;
        shapes[0] = pill(track, shade);
        shapes[1] = pill(runner, tint);
        break;
    }
    case Activity::speaking: // The mouth is there.
        break;
    case Activity::sleeping: {
        std::size_t begin = 0;
        const std::string_view snore{"z z z"};
        const auto breaths = static_cast<std::size_t>(elapsed / 1200 % 3);
        const auto text = decode_text(snore.substr(0, 1 + 2 * breaths));
        auto line = take_line(text, begin, area.width / layout.text_scale);
        if (area.height >= glyph_height * layout.text_scale) {
            place_line(line, area, layout.text_scale, tint);
            layer.lines[0] = line;
        }
        break;
    }
    case Activity::error: {
        auto stem = centered(area, unit, 4 * unit);
        shapes[0] = pill({stem.x, stem.y, unit, 2 * unit}, tint);
        shapes[1] = pill({stem.x, stem.y + 3 * unit, unit, unit}, tint);
        break;
    }
    }
}

} // namespace mikrobi::ui
