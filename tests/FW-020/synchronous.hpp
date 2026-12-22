#pragma once

#include "mikrobi/session/turn.hpp"
#include <doctest.h>

namespace session_test {
namespace s = mikrobi::session;

// The oracle's speaker consumes exactly the reported samples and its
// writer commits whole controls on handoff in the same clock tick.
struct Speaker final : s::Speaker {
    s::Count mute(s::Tag, s::Count reported) noexcept override { return reported; }
};
inline void complete(s::Turn &turn, s::Clock now, const s::Actions &batch) {
    for (std::size_t i = 0; i < batch.size; ++i) {
        const auto &a = batch.items[i];
        if (a.effect == s::Effect::cancel || a.effect == s::Effect::cancelled) {
            const auto out = turn.step(now, s::Written{a.tag, a.effect, now});
            REQUIRE(out.size == 0);
            REQUIRE(out.result == s::Result::accept);
        }
    }
}
} // namespace session_test
