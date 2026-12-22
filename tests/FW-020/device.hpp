#pragma once

#include "mikrobi/session/turn.hpp"
#include <doctest.h>

// A robot whose clock, observation times and write completions the test sets.
namespace session_test {
using namespace mikrobi::session;
namespace w = mikrobi::wire;

struct Output final : Speaker {
    Tag muted{};
    Count calls{}, extra{};
    Count mute(Tag key, Count reported) noexcept override {
        muted = key;
        ++calls;
        return reported + extra;
    }
};

struct Device {
    Output speaker;
    Turn turn{speaker};
    Device() {
        turn.step(0, Connected{1, "s1"});
        turn.step(0, Start{turn.tag()});
        turn.step(0, Commit{turn.tag(), true});
    }
    Actions peer(Clock now, w::Body body, Clock observed, Count stream = 0) {
        const w::Event msg{"s1", turn.state().turn, stream, body};
        return turn.step(now, Peer{1, msg, observed});
    }
    Tag play(Clock now = 0) {
        turn.step(now, Stop{turn.tag()});
        peer(now, w::ReplyBegin{"answer"}, now);
        peer(now, w::MediaBegin{"answer"}, now, 2);
        turn.step(now, Play{turn.tag()});
        REQUIRE(turn.state().phase == Phase::playing);
        return turn.tag();
    }
};

inline void check_retry(const Action &retry, Clock generation) {
    REQUIRE(retry.effect == Effect::retry_capture);
    CHECK(retry.tag.generation == generation);
    CHECK(retry.tag.turn == 0);
    CHECK(retry.tag.stream == 0);
    const auto &error = std::get<w::Error>(retry.detail);
    CHECK(error.code == "retry_capture");
    CHECK_FALSE(error.fatal);
    w::Codec codec;
    std::array<char, 256> bytes{};
    std::size_t written{};
    const w::Event event{"s1", retry.tag.turn, retry.tag.stream, error};
    CHECK(codec.encode(w::Sender::device, {{}, "s1"}, event, bytes.data(), bytes.size(), written) ==
          w::Status::accept);
}

inline void closed(const Actions &out) {
    REQUIRE(out.result == Result::close);
    REQUIRE(out.size > 0);
    const auto &last = out.items[out.size - 1];
    REQUIRE(last.effect == Effect::close);
    CHECK(std::get<Count>(last.detail) == 0);
}
} // namespace session_test
