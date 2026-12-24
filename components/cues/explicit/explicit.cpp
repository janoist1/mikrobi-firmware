#include "mikrobi/cues/explicit.hpp"

#include <array>

namespace mikrobi::cues {
namespace {
constexpr std::array<std::string_view, 8> captions{
    "",
    "Még nincs beállítva a kapcsolatom.",
    "Nincs wifi, most nem tudok beszélgetni.",
    "Nincs internet, most nem tudok beszélgetni.",
    "Nem érem el a szervert. Próbáld később!",
    "A szerver nem enged be. Szólj egy felnőttnek!",
    "Ez most nem sikerült. Próbáld újra!",
    "Nem értettem. Mondd újra!",
};

Notice notice_of(Way way) noexcept {
    return way == Way::open ? Notice::failed : static_cast<Notice>(way);
}
bool about_way(Notice notice) noexcept {
    return notice >= Notice::no_setup && notice <= Notice::refused;
}
static_assert(static_cast<int>(Notice::refused) == static_cast<int>(Way::refused));
} // namespace

std::string_view caption(Notice notice) noexcept {
    return captions[static_cast<std::size_t>(notice)];
}

void Explicit::tell(Notice notice, std::uint64_t now_us) noexcept {
    notice_ = notice;
    until_us_ = now_us + shown_us;
}

bool Explicit::over(const Facts &facts, std::uint64_t now_us) const noexcept {
    return now_us >= until_us_ || facts.working || (facts.opening && notice_ != Notice::unclear) ||
           (facts.way == Way::open && about_way(notice_));
}

std::optional<Cue> Explicit::judge(const Facts &facts, std::uint64_t now_us) noexcept {
    question_ = question_ || facts.questions != seen_.questions;
    const bool sure = facts.opener != By::phrase || question_;
    const auto sorry = [](bool sounds) {
        return sounds ? std::optional{Cue::sorry} : std::nullopt;
    };
    if (facts.attempt != By::itself && facts.way != Way::open) {
        tell(notice_of(facts.way), now_us);
        return sorry(facts.attempt == By::button);
    }
    if (facts.broken != seen_.broken) {
        tell(notice_of(facts.way), now_us);
        return sorry(sure);
    }
    if (facts.failed != seen_.failed) {
        tell(Notice::failed, now_us);
        // The server has excused itself already if there was a reply.
        return sorry(sure && facts.replies == replies_);
    }
    if (facts.empty != seen_.empty) {
        // Who listened on by itself, or after a false wake, and heard nobody just stops.
        if (facts.opener != By::button && !question_) {
            return std::nullopt;
        }
        tell(Notice::unclear, now_us);
        return facts.opener != By::itself ? std::optional{Cue::unclear} : std::nullopt;
    }
    if (over(facts, now_us)) {
        notice_ = Notice::none;
    }
    // Once, even if both sides close the upload. A reply that has begun already is answer enough.
    const bool now = facts.questions != seen_.questions && facts.thinking && !seen_.working;
    return now ? std::optional{Cue::heard} : std::nullopt;
}

Signal Explicit::step(const Facts &facts, std::uint64_t now_us) noexcept {
    const auto cue = judge(facts, now_us);
    if (facts.opening && !seen_.opening) {
        question_ = false;
        replies_ = facts.replies;
    }
    seen_ = facts;
    return {notice_, facts.opening || quiet_ ? std::nullopt : cue};
}

} // namespace mikrobi::cues
