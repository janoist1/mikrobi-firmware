#include "mikrobi/ui/eyes.hpp"

#include "motion.hpp"
#include "shapes.hpp"
#include "smooth.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace mikrobi::ui {
namespace {

constexpr std::uint16_t mint = 0x57f7;
constexpr std::uint16_t amber = 0xfdc6;
constexpr std::uint16_t white = 0xffff;
constexpr std::uint16_t silver = 0xb5b6;

// Of eyes and mouth: the activities in their order, then the emotions. Speaking and neutral take
// the emotion.
using Colors = std::array<std::uint16_t, 8 + emotion_count>;
constexpr Colors classic_colors{
    // Cyan, except for the error and the strongest feelings.
    0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f, 0x2493, 0xfd87, 0x3f1f, 0x3f1f,
    0x3f1f, 0x3f1f, 0x5d5f, 0xfac9, 0x5d5f, 0xfaf4, 0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f,
    0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f, 0x3f1f,
};
constexpr Colors modern_colors{
    0x463f, // neutral
    0x57f7, // attention
    0x57f7, // listening
    0xfdc6, // thinking
    0x463f, // buffering
    0x463f, // speaking
    0x3a10, // sleeping
    0xfa49, // error
    0x463f, // neutral
    0xff0a, // happy
    0xff0a, // laughing
    0xff0a, // funny
    0x5cdf, // sad
    0xfc40, // angry
    0x5cdf, // crying
    0xfb56, // loving
    0x5cdf, // embarrassed
    0xe7ff, // surprised
    0xe7ff, // shocked
    0xb55f, // thinking
    0x463f, // winking
    0x4df6, // cool
    0x4df6, // relaxed
    0xff0a, // delicious
    0xfb56, // kissy
    0x4df6, // confident
    0x4df6, // sleepy
    0xff0a, // silly
    0xb55f, // confused
};

struct Name {
    std::string_view name;
    Emotion emotion{};
};

constexpr std::array names{
    Name{"happy", Emotion::happy},
    Name{"laughing", Emotion::laughing},
    Name{"funny", Emotion::funny},
    Name{"sad", Emotion::sad},
    Name{"angry", Emotion::angry},
    Name{"crying", Emotion::crying},
    Name{"loving", Emotion::loving},
    Name{"embarrassed", Emotion::embarrassed},
    Name{"surprised", Emotion::surprised},
    Name{"shocked", Emotion::shocked},
    Name{"thinking", Emotion::thinking},
    Name{"winking", Emotion::winking},
    Name{"cool", Emotion::cool},
    Name{"relaxed", Emotion::relaxed},
    Name{"delicious", Emotion::delicious},
    Name{"kissy", Emotion::kissy},
    Name{"confident", Emotion::confident},
    Name{"sleepy", Emotion::sleepy},
    Name{"silly", Emotion::silly},
    Name{"confused", Emotion::confused},
    Name{"dont_understand", Emotion::confused},
};

} // namespace

Emotion emotion_named(std::string_view name) noexcept {
    const auto *found = std::find_if(names.begin(), names.end(),
                                     [name](const Name &entry) { return entry.name == name; });
    return found == names.end() ? Emotion::neutral : found->emotion;
}

Eyes::Eyes(Geometry size, std::uint32_t seed, const Style &style) noexcept
    : layout_(layout_for(size)), style_(style), classic_(seed), modern_(seed) {}

bool Eyes::update(const VisibleState &state, hal::MonotonicTime now) noexcept {
    const bool switched = state.activity != activity_;
    classic_.update(state.activity, state.emotion, now);
    modern_.update(state.activity, state.emotion, now);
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

std::uint16_t Eyes::color() const noexcept {
    const bool expressive = activity_ == Activity::neutral || activity_ == Activity::speaking;
    const auto &colors = style_.colors == Palette::classic ? classic_colors : modern_colors;
    return colors[expressive ? 8 + static_cast<std::size_t>(emotion_)
                             : static_cast<std::size_t>(activity_)];
}

// A thin line in a pause.
void Eyes::draw_modern_mouth(Layer &layer, int open) const noexcept {
    const auto area = layout_.regions[mark];
    const int unit = std::max(1, std::min(area.height / 4, area.width / 16));
    const int height = std::max(1, area.height * (32 + 224 * open / 255) / 256);
    layer.shapes[0] = pill(centered(area, (8 + 2 * open / 255) * unit, height), color());
}

// Seven bars, and a dot for each in a pause. Which of them are the high ones depends on the
// loudness, so they dance with the voice and never on their own.
void Eyes::draw_classic_mouth(Layer &layer, int open) const noexcept {
    const auto area = layout_.regions[mark];
    const int width = std::max(1, std::min(area.height / 8, area.width / 15));
    const auto tint = blend(0, color(), 22);
    for (int i = 0; i < 7; ++i) {
        const int dance = 115 + 141 * std::abs(sine(277 * i + 4 * open)) / 1024;
        const int share = dance * (5 - std::abs(i - 3)) / 5 * open / 255;
        auto bar = centered(area, width, area.height * (56 + share * 136 / 256) / 256);
        bar.x += (i - 3) * width * 9 / 4;
        layer.shapes[static_cast<std::size_t>(i)] = pill(bar, tint);
    }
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

void Eyes::draw(Scene &result, hal::MonotonicTime now) const noexcept {
    result.fill({});
    const auto &regions = layout_.regions;
    const bool speaking = activity_ == Activity::speaking;
    const int open = speaking ? std::max(int{loudness_}, falling(now)) : 0;
    // The mouth has the first shapes of its layer, so an effect can stand beside it.
    if (speaking && style_.mouth == MouthStyle::classic) {
        draw_classic_mouth(result[mark], open);
    } else if (speaking) {
        draw_modern_mouth(result[mark], open);
    }
    if (style_.eyes == EyeStyle::classic) {
        classic_.draw(result, layout_, color(), open, now);
    } else {
        modern_.draw(result, layout_, color(), now);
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
}

} // namespace mikrobi::ui
