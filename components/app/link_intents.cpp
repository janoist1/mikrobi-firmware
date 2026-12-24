// What the button, a wake phrase or the owner of the robot wants from the session.
#include "mikrobi/app/link.hpp"

#include <algorithm>
#include <utility>

namespace mikrobi::app {
using session::Phase;
using session::Result;

void Link::begin_marks(diag::Origin origin) noexcept {
    voice_.follow(marker_.begin(origin, clock_.now()));
}

// Turn takes a start only while idle, and a wake only with a free writer. During the short wait for
// the settlement of a cancel the wish is kept with the tag of its observation and offered again.
// Its mark stays at the press, so what was said while it waited is uploaded too.
bool Link::offer(const Wish &wish) noexcept {
    const auto phase = turn_.state().phase;
    if (!online() || stopping_us_ || (phase != Phase::idle && phase != Phase::waiting)) {
        return false; // No voice barge-in: a wake during a turn has no effect.
    }
    begin_marks(std::holds_alternative<session::Wake>(wish.opener) ? diag::Origin::wake
                                                                   : diag::Origin::button);
    wanted_ = wish;
    doubtful_ = wish.detected;
    phrase_us_ = now();
    offer_wanted();
    flush();
    settle_abort();
    return true;
}

void Link::offer_wanted() noexcept {
    if (!wanted_ || turn_.state().phase != Phase::idle || !writable()) {
        return;
    }
    const auto wish = *std::exchange(wanted_, std::nullopt);
    voice_.arm(wish.mark);
    resuming_ = false;
    stopped_ = wish.stops;
    detected_ = wish.detected;
    const auto result = std::visit([this](const auto &input) { return step(input); }, wish.opener);
    if (result == Result::retry) {
        wanted_ = wish;
    }
}

// Whether a press only confirms the wake phrase before it.
bool Link::confirms(std::uint64_t held_us) const noexcept {
    const auto phase = turn_.state().phase;
    const bool opens =
        wanted_ || phase == Phase::queued || phase == Phase::reserved || phase == Phase::capture;
    return doubtful_ && opens && now() < phrase_us_ + unsure_us + held_us;
}

bool Link::talk(std::uint32_t held_ms) noexcept {
    if (!online() || stopping_us_) {
        return false;
    }
    if (confirms(std::uint64_t{held_ms} * 1000)) {
        doubtful_ = false; // The next press ends the capture.
        note("talk_on", turn_.state().turn);
        return true;
    }
    switch (turn_.state().phase) {
    case Phase::capture:
        return finish();
    case Phase::queued:
        if (resuming_) { // The user wants to speak now anyway. The next press takes it back.
            resuming_ = false;
            note("talk");
            step(session::Start{turn_.tag()});
            break;
        }
        return cancel();
    case Phase::idle:
    case Phase::waiting:
        if (!wanted_) {
            note("talk");
            const auto heard = voice_.heard();
            const auto back = std::min({std::uint64_t{held_ms} * 16, mark_reach, heard});
            return offer({session::Start{turn_.tag()}, heard - back});
        }
        return cancel();  // The second press takes the first one back.
    case Phase::reserved: // The answer to a wake phrase has not begun either.
        return cancel();
    default:
        return interrupt();
    }
    return true;
}

// The press stops the reply, and the user speaks next. The capture opens once the cancel is settled
// and behind the acoustic tail, so nothing of the reply gets into it. Until then the next press
// takes it back.
bool Link::interrupt() noexcept {
    const bool acts = cancel();
    if (turn_.state().phase == Phase::waiting) { // Not after a lost connection.
        note("talk");
        offer({session::Start{turn_.tag()}, voice_.heard(), false, true});
    }
    return acts;
}

bool Link::finish() noexcept {
    if (turn_.state().phase != Phase::capture) {
        return false;
    }
    note("finish", turn_.state().turn);
    marker_.endpoint(clock_.now()); // Everything after this moment is cut off.
    voice_.finish();
    return true;
}

bool Link::cancel() noexcept { return give_up(session::Cause::button); }

void Link::fail() noexcept { give_up(session::Cause::media_gap); }

bool Link::give_up(session::Cause cause) noexcept {
    const auto phase = turn_.state().phase;
    const bool acts = wanted_ || (phase != Phase::idle && phase != Phase::waiting);
    if (wanted_) {
        marker_.finish(diag::Outcome::cancelled); // It has no turn yet that could end.
    }
    wanted_.reset();
    abort_turn(cause, now());
    flush();
    settle_abort();
    return acts;
}

bool Link::wake(session::Detector source, bool greeting) noexcept {
    return offer({session::Wake{turn_.tag(), source, greeting}, voice_.heard()});
}

} // namespace mikrobi::app
