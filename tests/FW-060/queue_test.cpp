#include "desktop.hpp"

#include <SDL3/SDL_events.h>
#include <doctest.h>

#include <array>
#include <memory>

namespace {
using namespace mikrobi::desktop;
using namespace mikrobi::hal;

constexpr Size panel{1, 1};

struct Queue final : Video, MonotonicClock {
    std::uint64_t us = 10;
    std::array<SDL_Event, 5> keys{};
    unsigned head = 0;
    unsigned tail = 0;
    SDL_EventType window_event = SDL_EVENT_FIRST;
    unsigned draws = 0;
    unsigned releases = 0;

    MonotonicTime now() const noexcept override { return {us}; }
    std::uint64_t ticks() const noexcept { return (us + 500) * 1000; }

    void enqueue(SDL_Scancode code, bool down = true) {
        auto &key = keys.at(tail++).key;
        key.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        key.down = down;
        key.scancode = code;
        key.timestamp = ticks();
    }
    bool poll_window(SDL_Event &input) noexcept override {
        if (window_event == SDL_EVENT_FIRST) {
            return false;
        }
        input.type = window_event;
        window_event = SDL_EVENT_FIRST;
        return true;
    }
    bool poll_event(SDL_Event &input, std::uint64_t &ticks_ns) noexcept override {
        ticks_ns = ticks();
        if (head == tail) {
            return poll_window(input);
        }
        input = keys[head++];
        return true;
    }
    bool draw(const Frame &) noexcept override {
        ++draws;
        return true;
    }
    void release() noexcept override { ++releases; }
};

struct Fixture {
    Queue queue;
    std::array<std::byte, 2> pixels{};
    std::unique_ptr<Window> window = std::make_unique<Window>(queue, panel);
    Desktop desk{queue, {pixels.data(), 1, 1, 2}, panel, window.get()};
    unsigned calls = 0;
    ButtonEvent last{};

    Status arm(unsigned generation, unsigned sequence = 1) {
        return desk.buttons.next({{{generation}, sequence}, {{1000}}},
                                 {this, [](void *context, const ButtonEvent &edge) noexcept {
                                      auto &fixture = *static_cast<Fixture *>(context);
                                      fixture.last = edge;
                                      ++fixture.calls;
                                  }});
    }
};
} // namespace

TEST_CASE("unread keys cannot block close quit or exposure") {
    for (auto stop : {SDL_EVENT_WINDOW_CLOSE_REQUESTED, SDL_EVENT_QUIT}) {
        for (bool armed : {false, true}) {
            Fixture f;
            if (armed) {
                REQUIRE(f.arm(1) == Status::ok);
            }
            f.queue.enqueue(SDL_SCANCODE_SPACE);
            f.queue.enqueue(SDL_SCANCODE_ESCAPE);
            CHECK(f.desk.pump());
            CHECK_FALSE(f.desk.poll());
            CHECK(f.calls == static_cast<unsigned>(armed));
            f.queue.window_event = SDL_EVENT_WINDOW_EXPOSED;
            CHECK(f.desk.pump());
            CHECK(f.queue.draws == 1);
            f.queue.window_event = stop;
            CHECK_FALSE(f.desk.pump());
            CHECK(f.queue.head == 1);
            CHECK(f.queue.releases == 1);
            CHECK(f.desk.poll());
            CHECK_FALSE(f.desk.poll());
        }
    }
}

TEST_CASE("cancel and new generations fence queued keys by observation time") {
    for (bool cancel : {true, false}) {
        Fixture f;
        REQUIRE(f.arm(1) == Status::ok);
        f.queue.us = 11;
        f.queue.enqueue(SDL_SCANCODE_UP);
        f.queue.enqueue(SDL_SCANCODE_ESCAPE);
        f.queue.enqueue(SDL_SCANCODE_UP, false);
        CHECK(f.desk.pump());
        CHECK(f.queue.head == 1);
        f.queue.us = 20;
        if (cancel) {
            f.desk.buttons.cancel({1});
        }
        f.desk.poll();
        CHECK(f.last.result.status == (cancel ? Status::cancelled : Status::ok));
        if (cancel) {
            CHECK(f.desk.pump());
            CHECK(f.queue.head == 3);
        }
        f.queue.us = 30;
        REQUIRE(f.arm(2) == Status::ok);
        f.queue.enqueue(SDL_SCANCODE_UP);
        f.queue.us = 31;
        f.queue.enqueue(SDL_SCANCODE_SPACE);
        CHECK(f.desk.pump());
        f.desk.poll();
        CHECK(f.calls == 2);
        CHECK(f.last.result.status == Status::ok);
        CHECK(f.last.button == Button::volume_up);
        CHECK(f.last.edge == ButtonEdge::pressed);
        CHECK(f.last.observed_at.us == 30);
        f.queue.us = 40;
        f.desk.buttons.cancel({1});
        REQUIRE(f.arm(2, 2) == Status::ok);
        CHECK(f.desk.pump());
        f.desk.poll();
        CHECK(f.calls == 3);
        CHECK(f.last.button == Button::primary);
        CHECK(f.last.observed_at.us == 31);
        f.desk.request_close();
        CHECK_FALSE(f.desk.pump());
        CHECK(f.desk.poll());
    }
}
