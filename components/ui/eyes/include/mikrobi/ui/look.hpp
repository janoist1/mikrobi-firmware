#ifndef MIKROBI_UI_LOOK_HPP
#define MIKROBI_UI_LOOK_HPP

#include <cstddef>
#include <cstdint>

namespace mikrobi::ui {

enum class Activity : std::uint8_t {
    neutral,
    attention, // A wake or button press was accepted and capture is not confirmed yet.
    listening,
    thinking,
    buffering,
    speaking,
    sleeping,
    error,
};

enum class Emotion : std::uint8_t {
    neutral,
    happy,
    laughing,
    funny,
    sad,
    angry,
    crying,
    loving,
    embarrassed,
    surprised,
    shocked,
    thinking,
    winking,
    cool,
    relaxed,
    delicious,
    kissy,
    confident,
    sleepy,
    silly,
    confused,
};
inline constexpr std::size_t emotion_count = 21;

// The owner of a robot chooses eyes, mouth and colors on their own, and any of them go together.
// `classic` is the face of the first firmware and `modern` that of FW-025.
enum class EyeStyle : std::uint8_t { classic, modern };
enum class MouthStyle : std::uint8_t { classic, modern };
enum class Palette : std::uint8_t { classic, modern };

struct Style {
    EyeStyle eyes{EyeStyle::classic}; // The defaults of every robot.
    MouthStyle mouth{MouthStyle::classic};
    Palette colors{Palette::classic};
};
constexpr bool operator==(const Style &left, const Style &right) noexcept {
    return left.eyes == right.eyes && left.mouth == right.mouth && left.colors == right.colors;
}

} // namespace mikrobi::ui
#endif
