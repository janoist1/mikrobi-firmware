#ifndef MIKROBI_CUES_TEXTS_HPP
#define MIKROBI_CUES_TEXTS_HPP

#include <array>
#include <string_view>

// All words that the robot itself puts on its screen. The server sends the rest.
// Another language is another namespace of this shape and the alias at the end.
namespace mikrobi::cues {

namespace hungarian {
// In the order of Notice. Two lines on the screen of the T25S at most.
inline constexpr std::array<std::string_view, 8> captions{
    "",
    "Még nincs beállítva a kapcsolatom.",
    "Nincs wifi, most nem tudok beszélgetni.",
    "Nincs internet, most nem tudok beszélgetni.",
    "Nem érem el a szervert. Próbáld később!",
    "A szerver nem enged be. Szólj egy felnőttnek!",
    "Ez most nem sikerült. Próbáld újra!",
    "Nem értettem. Mondd újra!",
};
inline constexpr std::string_view volume = "Hangerő "; // The level follows, such as "50%".
inline constexpr std::string_view low_battery = "Merülök, tölts fel!";
} // namespace hungarian

namespace texts = hungarian;

} // namespace mikrobi::cues

#endif
