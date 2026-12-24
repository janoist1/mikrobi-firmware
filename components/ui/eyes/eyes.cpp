#include "mikrobi/ui/eyes.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace mikrobi::ui {
namespace {

constexpr std::uint16_t sky = 0x463f;
constexpr std::uint16_t mint = 0x57f7;
constexpr std::uint16_t amber = 0xfdc6;
constexpr std::uint16_t coral = 0xfa49; // Reserved for errors.
constexpr std::uint16_t dusk = 0x3a10;
constexpr std::uint16_t shade = 0x2145;
constexpr std::uint16_t white = 0xffff;
constexpr std::uint16_t silver = 0xb5b6;

constexpr std::uint64_t ease_ms = 240;

struct Look {
    Pose pose{};
    std::uint16_t color{};
};

//                                  width height radius gaze lid slant cheek skew
constexpr std::array<Look, 10> emotions{{
    {{150, 200, 190, 0, 0, 0, 0, 0, 0}, sky},         // neutral
    {{165, 160, 256, 0, -20, 0, 0, 110, 0}, 0xff0a},  // happy
    {{185, 130, 256, 0, 30, 0, 0, 160, 0}, 0xff0a},   // laughing
    {{145, 165, 200, 0, 90, 50, -50, 0, 0}, 0x5cdf},  // sad
    {{160, 160, 130, 0, 20, 60, 60, 0, 0}, 0xfc40},   // angry
    {{180, 245, 256, 0, 0, 0, 0, 0, 0}, 0xe7ff},      // surprised
    {{175, 185, 256, 0, -40, 0, 0, 60, 0}, 0xfb56},   // loving
    {{155, 185, 220, 0, 0, 0, 0, 30, 225}, sky},      // winking
    {{145, 190, 190, 90, -60, 0, 0, 0, 110}, 0xb55f}, // confused
    {{165, 140, 200, 0, 40, 90, 0, 0, 0}, 0x4df6},    // relaxed
}};

// Indexed by activity. Neutral and speaking take the emotion instead.
constexpr std::array<Look, 8> activities{{
    emotions[0],
    {{185, 245, 220, 0, -30, 0, 0, 0, 0}, mint},    // attention
    {{170, 225, 200, 0, 0, 0, 0, 0, 0}, mint},      // listening
    {{150, 170, 190, 0, -160, 40, 0, 0, 0}, amber}, // thinking
    {{150, 170, 190, 0, 0, 80, 0, 0, 0}, sky},      // buffering
    emotions[0],
    {{190, 0, 256, 0, 90, 0, 0, 0, 0}, dusk},       // sleeping
    {{150, 170, 160, 0, 60, 70, -60, 0, 0}, coral}, // error
}};

struct Name {
    std::string_view name;
    Emotion emotion{};
};

constexpr std::array names{
    Name{"happy", Emotion::happy},       Name{"laughing", Emotion::laughing},
    Name{"funny", Emotion::laughing},    Name{"silly", Emotion::laughing},
    Name{"sad", Emotion::sad},           Name{"crying", Emotion::sad},
    Name{"angry", Emotion::angry},       Name{"surprised", Emotion::surprised},
    Name{"shocked", Emotion::surprised}, Name{"loving", Emotion::loving},
    Name{"kissy", Emotion::loving},      Name{"winking", Emotion::winking},
    Name{"confused", Emotion::confused}, Name{"thinking", Emotion::confused},
    Name{"embarrassed", Emotion::sad},   Name{"relaxed", Emotion::relaxed},
    Name{"cool", Emotion::relaxed},      Name{"confident", Emotion::relaxed},
    Name{"delicious", Emotion::happy},   Name{"sleepy", Emotion::relaxed},
};

const Look &look(Activity activity, Emotion emotion) noexcept {
    if (activity == Activity::neutral || activity == Activity::speaking) {
        const auto index = static_cast<std::size_t>(emotion);
        return emotions[index];
    }
    const auto index = static_cast<std::size_t>(activity);
    return activities[index];
}

std::uint64_t elapsed_ms(hal::MonotonicTime since, hal::MonotonicTime now) noexcept {
    return now.us > since.us ? (now.us - since.us) / 1000 : 0;
}

// A well mixed 32-bit value for one time window of one seed.
std::uint32_t noise(std::uint32_t seed, std::uint64_t window) noexcept {
    auto value = static_cast<std::uint32_t>(window) * 0x9e3779b1U + seed;
    value = (value ^ (value >> 16U)) * 0x85ebca6bU;
    value = (value ^ (value >> 13U)) * 0xc2b2ae35U;
    return value ^ (value >> 16U);
}

// Smooth start and stop over `length`, 0 to 256.
int eased(std::uint64_t elapsed, std::uint64_t length) noexcept {
    const auto t = static_cast<int>(std::min(elapsed, length) * 256 / length);
    return t * t * (768 - 2 * t) / 65536;
}

// Rises and falls once per period, 0 to 256.
int wave(std::uint64_t elapsed, std::uint64_t period) noexcept {
    const auto phase = static_cast<int>(elapsed % period * 512 / period);
    return phase <= 256 ? phase : 512 - phase;
}

int mix(int from, int to, int share) noexcept { return from + (to - from) * share / 256; }

Pose mix(const Pose &a, const Pose &b, int share) noexcept {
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

Rect centered(Rect area, int width, int height) noexcept {
    return {area.x + (area.width - width) / 2, area.y + (area.height - height) / 2, width, height};
}

Shape pill(Rect box, std::uint16_t color) noexcept {
    return {Kind::rounded, box, std::min(box.width, box.height) / 2, 0, 0, color};
}

} // namespace

Emotion emotion_named(std::string_view name) noexcept {
    const auto *found = std::find_if(names.begin(), names.end(),
                                     [name](const Name &entry) { return entry.name == name; });
    return found == names.end() ? Emotion::neutral : found->emotion;
}

Eyes::Eyes(Geometry size, std::uint32_t seed) noexcept
    : layout_(layout_for(size)), seed_(seed), from_(emotions[0].pose) {}

bool Eyes::update(const VisibleState &state, hal::MonotonicTime now) noexcept {
    const bool switched = state.activity != activity_;
    if (&look(state.activity, state.emotion) != &look(activity_, emotion_)) {
        from_ = pose(now);
        pose_since_ = now;
    }
    if (switched) {
        activity_since_ = now;
    }
    activity_ = state.activity;
    emotion_ = state.emotion;
    jobs_ = state.jobs;
    battery_ = state.battery;
    battery_percent_ = state.battery_percent;
    const auto words = decode_text(state.caption);
    if (!(words == caption_)) {
        caption_ = words;
        caption_since_ = now;
    }
    transit_ = decode_text(state.transit);
    return switched;
}

// What is left of the last peak.
int Eyes::falling(hal::MonotonicTime now) const noexcept {
    const auto passed = std::min(elapsed_ms(peak_since_, now), close_ms);
    return static_cast<int>(peak_ * (close_ms - passed) / close_ms);
}

void Eyes::sound(std::uint8_t loudness, hal::MonotonicTime now) noexcept {
    const auto open = std::max(loudness_, loudness); // The one before counts up to now.
    if (open >= falling(now)) {
        peak_ = open;
        peak_since_ = now;
    }
    loudness_ = loudness;
}

std::uint16_t Eyes::color() const noexcept { return look(activity_, emotion_).color; }

Pose Eyes::pose(hal::MonotonicTime now) const noexcept {
    return mix(from_, look(activity_, emotion_).pose, eased(elapsed_ms(pose_since_, now), ease_ms));
}

Pose Eyes::animated(hal::MonotonicTime now) const noexcept {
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

void Eyes::draw_eye(Layer &layer, Rect region, const Pose &face, bool right) const noexcept {
    const int thin = std::min(region.height, 2 * layout_.text_scale);
    const int width = std::max(1, region.width * std::clamp(face.width, 0, 256) / 256);
    const int open = right ? mix(face.height, 0, std::clamp(face.skew, 0, 256)) : face.height;
    const int height = std::max(thin, region.height * std::clamp(open, 0, 256) / 256);
    const int slack_x = region.width - width;
    const int slack_y = region.height - height;
    const Rect body{region.x + slack_x * (256 + std::clamp(face.gaze_x, -256, 256)) / 512,
                    region.y + slack_y * (256 + std::clamp(face.gaze_y, -256, 256)) / 512, width,
                    height};
    const int radius = std::min(width, height) * std::clamp(face.radius, 0, 256) / 512;
    layer.shapes[0] = {Kind::rounded, body, radius, 0, 0, color()};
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

void Eyes::draw_mark(Layer &layer, std::uint64_t elapsed) const noexcept {
    const auto area = layout_.regions[mark];
    const int unit = std::max(1, std::min(area.height / 4, area.width / 16));
    const auto tint = color();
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
    case Activity::speaking: // See draw_mouth.
        break;
    case Activity::sleeping: {
        std::size_t begin = 0;
        const std::string_view snore{"z z z"};
        const auto breaths = static_cast<std::size_t>(elapsed / 1200 % 3);
        const auto text = decode_text(snore.substr(0, 1 + 2 * breaths));
        auto line = take_line(text, begin, area.width / layout_.text_scale);
        if (area.height >= glyph_height * layout_.text_scale) {
            place_line(line, area, layout_.text_scale, tint);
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

// A thin line in a pause.
void Eyes::draw_mouth(Layer &layer, int open) const noexcept {
    const auto area = layout_.regions[mark];
    const int unit = std::max(1, std::min(area.height / 4, area.width / 16));
    const int height = std::max(1, area.height * (32 + 224 * open / 255) / 256);
    layer.shapes[0] = pill(centered(area, (8 + 2 * open / 255) * unit, height), color());
}

// An outline with a pole and a filling as long as the charge.
void Eyes::draw_battery(Layer &layer) const noexcept {
    const int unit = layout_.text_scale;
    const auto tint = battery_ == Battery::low        ? amber
                      : battery_ == Battery::external ? mint
                                                      : silver;
    const auto body = centered(layout_.regions[badge], 11 * unit, 6 * unit);
    const Rect hollow{body.x + unit, body.y + unit, body.width - 2 * unit, body.height - 2 * unit};
    auto filling = hollow;
    filling.width = std::max(1, hollow.width * std::min<int>(battery_percent_, 100) / 100);
    layer.shapes[0] = {Kind::rounded, body, unit, 0, 0, tint};
    layer.shapes[1] = {Kind::rounded, hollow, 0, 0, 0, 0};
    layer.shapes[2] = {Kind::rounded, filling, 0, 0, 0, tint};
    layer.shapes[3] = {
        Kind::rounded, {body.x + body.width, body.y + 2 * unit, unit, 2 * unit}, 0, 0, 0, tint};
}

// Two lines per page. Each page stays for its reading time, the last one until it is replaced.
void Eyes::draw_caption(Layer &layer, hal::MonotonicTime now) const noexcept {
    const auto area = layout_.regions[caption];
    const int cells = area.width / layout_.text_scale;
    auto remaining = elapsed_ms(caption_since_, now);
    std::size_t begin = 0;
    while (begin < caption_.size) {
        const auto start = begin;
        layer.lines[0] = take_line(caption_, begin, cells);
        layer.lines[1] = take_line(caption_, begin, cells);
        const auto dwell = 600 + 60 * static_cast<std::uint64_t>(begin - start);
        if (remaining < dwell) {
            break;
        }
        remaining -= dwell;
    }
    const int half = area.height / 2;
    place_line(layer.lines[0], {area.x, area.y, area.width, half}, layout_.text_scale, white);
    place_line(layer.lines[1], {area.x, area.y + half, area.width, half}, layout_.text_scale,
               white);
}

Scene Eyes::scene(hal::MonotonicTime now) const noexcept {
    Scene result{};
    const auto &regions = layout_.regions;
    const auto face = animated(now);
    draw_eye(result[left_eye], regions[left_eye], face, false);
    draw_eye(result[right_eye], regions[right_eye], face, true);
    if (activity_ == Activity::speaking) {
        draw_mouth(result[mark], std::max(int{loudness_}, falling(now)));
    } else {
        draw_mark(result[mark], elapsed_ms(activity_since_, now));
    }
    draw_caption(result[caption], now);

    if (jobs_ != 0) {
        const auto area = regions[badge];
        const std::array<char, 2> label{static_cast<char>('0' + std::min<int>(jobs_, 9)), '+'};
        auto &line = result[badge].lines[0];
        line = fit_line(decode_text({label.data(), jobs_ > 9 ? 2U : 1U}),
                        area.width / layout_.text_scale);
        place_line(line, area, layout_.text_scale, 0);
        result[badge].shapes[0] = pill(area, amber);
    } else if (battery_ != Battery::hidden) {
        draw_battery(result[badge]);
    }
    auto &info = result[transit].lines[0];
    info = fit_line(transit_, regions[transit].width / layout_.text_scale);
    place_line(info, regions[transit], layout_.text_scale, silver);

    for (std::size_t i = 0; i < region_count; ++i) {
        for (const auto &shape : result[i].shapes) {
            MIKROBI_ENSURE(contains(regions[i], shape.box));
        }
        for (const auto &line : result[i].lines) {
            MIKROBI_ENSURE(contains(regions[i], line.box()));
        }
    }
    return result;
}

} // namespace mikrobi::ui
