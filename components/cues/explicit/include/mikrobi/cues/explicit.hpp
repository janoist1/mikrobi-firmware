#ifndef MIKROBI_CUES_EXPLICIT_HPP
#define MIKROBI_CUES_EXPLICIT_HPP

#include <cstdint>
#include <optional>
#include <string_view>

#include "mikrobi/cues/tone.hpp"

namespace mikrobi::cues {

// How far the robot can reach right now.
enum class Way : std::uint8_t { open, no_setup, no_wifi, no_internet, no_server, refused };

// What the screen says for a while.
enum class Notice : std::uint8_t {
    none,
    no_setup, // From here on in the order of Way.
    no_wifi,
    no_internet,
    no_server,
    refused,
    failed,  // The turn ended without what the user wanted.
    unclear, // Nothing was understood.
};
// In Hungarian. Two lines on the screen of the T25S at most, empty for none.
std::string_view caption(Notice notice) noexcept;
// Whether the eyes look like an error while it shows.
constexpr bool error(Notice notice) noexcept {
    return notice != Notice::none && notice != Notice::unclear;
}

// Who wanted a turn. A wake phrase may be a false one, so it alone makes no sound.
enum class By : std::uint8_t { itself, phrase, button };

// The session as the owner sees it after each pass. The counts only grow.
struct Facts {
    Way way{};
    By attempt{};    // Who wanted a turn in this pass and got none. `itself` for nobody.
    By opener{};     // Of the latest turn. Who confirms a phrase with the button is the opener.
    bool opening{};  // The microphone is open for a question or will be next.
    bool working{};  // From the end of the question to the end of the turn.
    bool thinking{}; // The part of it before any reply.
    std::uint32_t questions{}; // Uploads that ended, but not because nobody spoke.
    std::uint32_t empty{};     // Turns without a word in them.
    std::uint32_t failed{};    // Turns that the server could not do.
    std::uint32_t broken{};    // Turns that were lost, also without a server.
    std::uint32_t replies{};   // Reply streams that were heard.
};

struct Signal {
    Notice notice{};
    std::optional<Cue> cue; // To play now.
};

// Decides what the robot tells about itself, without a clock or a device of its own.
//
// No sound at the start of listening. The robot cannot hear while it plays: the shortest cue takes
// 80 ms, the capture trails it by 20 ms and the acoustic tail is 200 ms. Speech in these 300 ms
// would be lost, and after "Mikrobi" people speak on without a pause. So the eyes alone show it,
// and no cue ever plays while the microphone is open or about to open. For the same reason an
// automatic resume stays visual.
class Explicit {
  public:
    static constexpr std::uint64_t shown_us = 4'000'000;

    explicit Explicit(bool quiet = false) noexcept : quiet_(quiet) {}
    // Once per pass.
    Signal step(const Facts &facts, std::uint64_t now_us) noexcept;

  private:
    std::optional<Cue> judge(const Facts &facts, std::uint64_t now_us) noexcept;
    void tell(Notice notice, std::uint64_t now_us) noexcept;
    bool over(const Facts &facts, std::uint64_t now_us) const noexcept;

    const bool quiet_; // Everything stays visible, nothing sounds.
    Facts seen_{};
    std::uint32_t replies_ = 0; // Before the latest capture.
    bool question_ = false;     // The latest turn had one.
    Notice notice_ = Notice::none;
    std::uint64_t until_us_ = 0;
};

} // namespace mikrobi::cues

#endif
