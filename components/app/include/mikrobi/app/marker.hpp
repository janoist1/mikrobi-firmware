#ifndef MIKROBI_APP_MARKER_HPP
#define MIKROBI_APP_MARKER_HPP

#include "mikrobi/diagnostics/recorder.hpp"

namespace mikrobi::app {

// What one task tells the diagnostics about one turn. The task that opens the turn hands its
// attempt to the others together with the work. Without a recorder nothing happens.
class Marker {
  public:
    explicit Marker(diag::Recorder *recorder) noexcept : recorder_(recorder) {}

    diag::Attempt begin(diag::Origin origin, hal::MonotonicTime at) noexcept {
        finish(diag::Outcome::cancelled); // A turn that nobody ended.
        follow(recorder_ ? recorder_->begin(origin, at) : diag::Attempt{});
        open_ = attempt_.value != 0;
        return attempt_;
    }
    void follow(diag::Attempt attempt) noexcept {
        attempt_ = attempt;
        seen_ = 0;
        open_ = ended_ = false;
    }
    // Once per turn. Only the detector of speech may change its mind.
    void mark(diag::Event event, hal::MonotonicTime at) noexcept {
        const auto bit = 1U << static_cast<unsigned>(event);
        const bool repeats = event == diag::Event::vad_started || event == diag::Event::vad_ended;
        if (attempt_.value != 0 && ((seen_ & bit) == 0 || repeats)) {
            seen_ |= bit;
            recorder_->mark(attempt_, event, at);
        }
    }
    // The upload has ended. What the detector of speech hears from now on is noise.
    void endpoint(hal::MonotonicTime at) noexcept {
        if (attempt_.value != 0 && !ended_) {
            ended_ = true;
            recorder_->endpoint(attempt_, at);
        }
    }
    void finish(diag::Outcome outcome) noexcept {
        if (open_) {
            open_ = false;
            recorder_->finish(attempt_, outcome);
        }
    }

  private:
    static_assert(diag::event_count <= 32, "one bit per event");
    diag::Recorder *const recorder_;
    diag::Attempt attempt_;
    std::uint32_t seen_ = 0;
    bool open_ = false;  // Begun here and not finished.
    bool ended_ = false; // Its upload.
};

} // namespace mikrobi::app

#endif
