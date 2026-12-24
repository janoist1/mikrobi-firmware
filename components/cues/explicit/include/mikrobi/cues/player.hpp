#ifndef MIKROBI_CUES_PLAYER_HPP
#define MIKROBI_CUES_PLAYER_HPP

#include <optional>

#include "mikrobi/audio/playout.hpp"
#include "mikrobi/cues/tone.hpp"

namespace mikrobi::cues {

// Plays one cue on the port of the replies, while no reply uses it. Same owner and same slots. A
// failure of the device ends the cue, and nobody else hears of it.
class Player {
  public:
    Player(hal::AudioPlayback &port, audio::PlaybackPool &pool, hal::BufferHandle first) noexcept
        : port_(port), pool_(pool), first_(first) {}
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    // Only with an idle pool. The generation is new on this port.
    void start(Cue cue, hal::Generation generation) noexcept;
    void poll() noexcept;
    // At once. What the device already has may still sound, 12 ms on the board.
    void stop() noexcept;
    // Until the device has sent everything.
    bool busy() const noexcept { return tone_.has_value(); }

  private:
    static constexpr unsigned slots = 7; // Those of audio::Playout.
    static constexpr unsigned block = 240;
    static void complete(void *owner, const hal::PlayedAudio &event) noexcept;
    void refill() noexcept;
    void finish() noexcept;

    hal::AudioPlayback &port_;
    audio::PlaybackPool &pool_;
    const hal::BufferHandle first_;
    std::optional<Tone> tone_;
    hal::Generation generation_{};
    unsigned blocks_ = 0, returned_ = 0; // The slots are used in turn.
    unsigned filled_ = 0;                // Samples in the next slot that the port did not take yet.
    std::uint64_t samples_ = 0;
    bool over_ = false; // No more blocks follow.
};

} // namespace mikrobi::cues

#endif
