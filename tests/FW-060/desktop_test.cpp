#include "desktop.hpp"

#include <SDL3/SDL_events.h>
#include <doctest.h>

#include <array>
#include <cstring>
#include <future>
#include <memory>
#include <thread>

namespace {
using namespace mikrobi::desktop;
using namespace mikrobi::hal;

constexpr Size panel{296, 240}; // The pinned digests belong to this size.

struct Clock final : MonotonicClock {
    std::uint64_t us = 0;
    MonotonicTime now() const noexcept override { return {us}; }
};

template <class Event> struct Results {
    Event last{};
    unsigned count = 0;
    Receiver<Event> receiver() noexcept {
        return {this, [](void *context, const Event &event) noexcept {
                    auto &results = *static_cast<Results *>(context);
                    results.last = event;
                    ++results.count;
                }};
    }
};

struct Monitor : Video {
    Frame seen{};
    unsigned draws = 0;
    unsigned releases = 0;
    bool succeeds = true;
    Desktop *poll_on_release = nullptr;
    bool early_shutdown = false;
    bool draw(const Frame &frame) noexcept override {
        seen = frame;
        ++draws;
        return succeeds;
    }
    void release() noexcept override {
        if (poll_on_release) {
            early_shutdown = poll_on_release->poll();
        }
        ++releases;
    }
};

struct Fixture {
    Clock clock;
    std::array<std::byte, 32> pixels{};
    PixelPool pool{pixels.data(), 3, 2, 16};
    Results<BufferCompletion> transfers;
    Results<ButtonEvent> keys;
    DisplayStrip pattern{{{3, 1}, 11}, 294, 238, 2, 2, 7};
    Fixture() {
        const std::uint16_t top[] = {0xf800, 0x07e0};
        const std::uint16_t bottom[] = {0x001f, 0xabcd};
        std::memcpy(pixels.data() + 16, top, sizeof(top));
        std::memcpy(pixels.data() + 23, bottom, sizeof(bottom));
    }
};

Request request(unsigned sequence, unsigned generation = 1, unsigned deadline = 1000000) {
    return {{{generation}, sequence}, {{deadline}}};
}

} // namespace

TEST_CASE("fixed ticks match headless and window RGB565 digests") {
    Fixture f;
    Fixture other;
    auto video = std::make_unique<Monitor>();
    auto window = std::make_unique<Window>(*video, panel);
    Desktop gui(f.clock, f.pool, panel, window.get());
    Desktop headless(f.clock, other.pool, panel);
    CHECK(headless.screen.frame().digest() == 0x0a1459c5U);
    for (unsigned tick : {1U, 2U}) {
        f.clock.us = tick * 10'000ULL;
        if (tick == 2) {
            f.pattern = {{{3, 0}, 2}, 0, 0, 1, 1, 2};
            const std::uint16_t word = 0x1234;
            std::memcpy(f.pixels.data(), &word, sizeof(word));
            std::memcpy(other.pixels.data(), &word, sizeof(word));
        }
        REQUIRE(gui.screen.present(request(tick), f.pattern, f.transfers.receiver()) == Status::ok);
        REQUIRE(headless.screen.present(request(tick), f.pattern, other.transfers.receiver()) ==
                Status::ok);
        CHECK_FALSE(gui.poll());
        CHECK_FALSE(headless.poll());
        f.pixels.fill(std::byte{0});
        REQUIRE(gui.pump());
        CHECK(video->draws == tick);
        CHECK(video->seen.at.us == f.clock.us);
        CHECK(headless.screen.frame().at.us == f.clock.us);
        CHECK(headless.screen.frame().digest() == (tick == 1 ? 0x2a80e407U : 0x34df9e39U));
        CHECK(video->seen.digest() == headless.screen.frame().digest());
        CHECK(f.transfers.last.bytes == f.pattern.pixels.bytes);
        CHECK(f.transfers.last.buffer == f.pattern.pixels.handle);
    }
    gui.request_close();
    CHECK_FALSE(gui.pump());
    CHECK(gui.poll());
}

TEST_CASE("expiry during transfer preserves the last good frame") {
    struct Ticking final : MonotonicClock {
        mutable std::uint64_t us = 0;
        MonotonicTime now() const noexcept override { return {us++}; }
    } clock;
    Fixture f;
    Desktop desk(clock, f.pool, panel);
    REQUIRE(desk.screen.present(request(1, 1, 2), f.pattern, f.transfers.receiver()) == Status::ok);
    desk.poll();
    CHECK(f.transfers.last.result.status == Status::timed_out);
    CHECK(f.transfers.last.bytes == 0);
    CHECK(desk.screen.frame().digest() == 0x0a1459c5U);
    REQUIRE(desk.screen.present(request(2), f.pattern, f.transfers.receiver()) == Status::ok);
    desk.poll();
    CHECK(f.transfers.last.result.status == Status::ok);
    CHECK(desk.screen.frame().digest() == 0x2a80e407U);
}

TEST_CASE("invalid strip bounds and unavailable slots never take a loan") {
    Fixture f;
    Desktop desk(f.clock, f.pool, panel);
    std::array<DisplayStrip, 7> invalid{};
    invalid.fill(f.pattern);
    ++invalid[0].x;
    ++invalid[1].y;
    --invalid[2].pixels.bytes;
    invalid[3].stride_bytes = 3;
    ++invalid[4].pixels.handle.pool;
    ++invalid[5].pixels.handle.slot;
    invalid[6].pixels.bytes = 17;
    for (const auto &strip : invalid) {
        CHECK(desk.screen.present(request(1), strip, f.transfers.receiver()) == Status::invalid);
    }
    CHECK(desk.screen.present(request(1), f.pattern, {}) == Status::invalid);
    desk.screen.poll();
    CHECK(f.transfers.count == 0);
}

TEST_CASE("poll returns each cancelled or expired strip exactly once") {
    Fixture f;
    Desktop desk(f.clock, f.pool, panel);
    auto submit = [&](Request r) {
        return desk.screen.present(r, f.pattern, f.transfers.receiver());
    };
    CHECK(submit(request(0)) == Status::invalid);
    REQUIRE(submit(request(1, 1, 5)) == Status::ok);
    CHECK(submit(request(2)) == Status::busy);
    desk.screen.cancel({1});
    f.clock.us = 5;
    desk.screen.cancel({1});
    CHECK(f.transfers.count == 0);
    desk.screen.poll();
    desk.screen.poll();
    CHECK(f.transfers.count == 1);
    CHECK(f.transfers.last.result.operation == request(1).operation);
    CHECK(f.transfers.last.result.status == Status::cancelled);
    CHECK(f.transfers.last.buffer == f.pattern.pixels.handle);
    CHECK(f.transfers.last.bytes == 0);
    CHECK(submit(request(2)) == Status::stale);
    CHECK(submit(request(1, 2, 5)) == Status::timed_out);
    REQUIRE(submit(request(1, 2, 6)) == Status::ok);
    f.clock.us = 6;
    desk.screen.poll();
    CHECK(f.transfers.last.result.status == Status::timed_out);
    CHECK(f.transfers.count == 2);
    CHECK(desk.screen.frame().digest() == 0x0a1459c5U);
    CHECK(submit(request(1, 2)) == Status::invalid);
}

SDL_Event key_event(SDL_Scancode code, bool down, bool repeat = false) {
    SDL_Event event{};
    event.key.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = code;
    event.key.down = down;
    event.key.repeat = repeat;
    return event;
}

TEST_CASE("script and window agree on start stop abort and volume holds") {
    Fixture f;
    Fixture other;
    Desktop script(f.clock, f.pool, panel);
    Desktop gui(f.clock, other.pool, panel);
    struct Binding {
        Key key;
        SDL_Scancode code;
        Button button;
    };
    constexpr Binding bindings[] = {{Key::space, SDL_SCANCODE_SPACE, Button::primary},
                                    {Key::enter, SDL_SCANCODE_RETURN, Button::primary},
                                    {Key::escape, SDL_SCANCODE_ESCAPE, Button::primary},
                                    {Key::up, SDL_SCANCODE_UP, Button::volume_up},
                                    {Key::down, SDL_SCANCODE_DOWN, Button::volume_down}};
    unsigned seq = 0;
    for (const auto &binding : bindings) {
        for (bool down : {true, false}) {
            const auto r = request(++seq);
            REQUIRE(script.buttons.next(r, f.keys.receiver()) == Status::ok);
            REQUIRE(gui.buttons.next(r, other.keys.receiver()) == Status::ok);
            f.clock.us += down ? 100 : 80000;
            const auto at = f.clock.us;
            script.buttons.key(binding.key, down);
            gui.event(key_event(binding.code, down));
            ++f.clock.us;
            script.poll();
            gui.poll();
            for (const auto *result : {&f.keys, &other.keys}) {
                CHECK(result->count == seq);
                CHECK(result->last.result.operation == r.operation);
                CHECK(result->last.result.status == Status::ok);
                CHECK(result->last.button == binding.button);
                CHECK(result->last.edge == (down ? ButtonEdge::pressed : ButtonEdge::released));
                CHECK(result->last.observed_at.us == at);
            }
        }
    }
}

TEST_CASE("repeat noise and overlapping primary keys preserve physical edges") {
    Fixture f;
    Desktop desk(f.clock, f.pool, panel);
    REQUIRE(desk.buttons.next(request(1), f.keys.receiver()) == Status::ok);
    desk.event(key_event(SDL_SCANCODE_ESCAPE, true, true));
    desk.event(key_event(SDL_SCANCODE_X, true));
    desk.event(key_event(SDL_SCANCODE_SPACE, false));
    desk.poll();
    CHECK(f.keys.count == 0);
    desk.event(key_event(SDL_SCANCODE_SPACE, true));
    desk.poll();
    CHECK(f.keys.count == 1);
    REQUIRE(desk.buttons.next(request(2), f.keys.receiver()) == Status::ok);
    desk.event(key_event(SDL_SCANCODE_SPACE, true, true));
    desk.event(key_event(SDL_SCANCODE_SPACE, true));
    desk.event(key_event(SDL_SCANCODE_RETURN, true));
    desk.event(key_event(SDL_SCANCODE_SPACE, false));
    desk.poll();
    CHECK(f.keys.count == 1);
    SDL_Event lost{};
    lost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    desk.event(lost);
    desk.poll();
    CHECK(f.keys.count == 2);
    CHECK(f.keys.last.edge == ButtonEdge::released);
}

TEST_CASE("button reads fence old edges and report overruns") {
    Fixture f;
    Desktop desk(f.clock, f.pool, panel);
    auto read = [&](Request r) { return desk.buttons.next(r, f.keys.receiver()); };
    desk.buttons.key(Key::up, true);
    REQUIRE(read(request(1)) == Status::ok);
    CHECK(read(request(2)) == Status::busy);
    desk.poll();
    CHECK(f.keys.count == 0);
    desk.buttons.key(Key::up, false);
    desk.buttons.cancel({1});
    desk.poll();
    CHECK(f.keys.last.result.status == Status::cancelled);
    CHECK(read(request(2)) == Status::stale);
    REQUIRE(read(request(1, 2, 10)) == Status::ok);
    desk.poll();
    CHECK(f.keys.count == 1);
    f.clock.us = 10;
    desk.buttons.cancel({2});
    desk.poll();
    CHECK(f.keys.last.result.status == Status::timed_out);
    REQUIRE(read(request(1, 3)) == Status::ok);
    desk.buttons.key(Key::down, true);
    desk.buttons.key(Key::down, false);
    desk.poll();
    CHECK(f.keys.last.result.status == Status::io_error);
    CHECK(f.keys.count == 3);
}

struct Stalled final : Video {
    std::promise<void> entered;
    std::promise<void> resume;
    unsigned releases = 0;
    std::uint32_t before = 0;
    std::uint32_t after = 0;
    bool draw(const Frame &frame) noexcept override {
        before = frame.digest();
        entered.set_value();
        resume.get_future().wait();
        after = frame.digest();
        return true;
    }
    void release() noexcept override { ++releases; }
};

TEST_CASE("a stalled draw drops intermediate snapshots and preserves the newest") {
    Fixture f;
    auto video = std::make_unique<Monitor>();
    auto window = std::make_unique<Window>(*video, panel);
    Desktop desk(f.clock, f.pool, panel, window.get());
    for (unsigned i = 1; i <= 20; ++i) {
        f.clock.us = i;
        REQUIRE(desk.screen.present(request(i), f.pattern, f.transfers.receiver()) == Status::ok);
        desk.poll();
    }
    CHECK(f.transfers.count == 20);
    CHECK(window->undrawn_strip_snapshots() == 19);
    CHECK(desk.pump());
    CHECK(desk.pump());
    CHECK(video->draws == 1);
    CHECK(video->seen.at.us == 20);
    desk.request_close();
    CHECK_FALSE(desk.pump());
    CHECK(desk.poll());
}

void close_with_pending_work(Desktop &desk, Fixture &f, const Stalled &video) {
    CHECK(desk.screen.present(request(6), f.pattern, f.transfers.receiver()) == Status::ok);
    CHECK(desk.buttons.next(request(1), f.keys.receiver()) == Status::ok);
    desk.request_close();
    CHECK_FALSE(desk.poll());
    CHECK(f.transfers.count == 6);
    CHECK(f.transfers.last.result.status == Status::cancelled);
    CHECK(f.transfers.last.bytes == 0);
    CHECK(f.keys.last.result.status == Status::cancelled);
    CHECK(desk.screen.present(request(7), f.pattern, f.transfers.receiver()) ==
          Status::unavailable);
    CHECK(desk.buttons.next(request(2), f.keys.receiver()) == Status::unavailable);
    CHECK(video.releases == 0);
}

TEST_CASE("close during presentation drains loans before one shutdown") {
    Fixture f;
    Stalled video;
    auto window = std::make_unique<Window>(video, panel);
    Desktop desk(f.clock, f.pool, panel, window.get());
    auto submit = [&](unsigned i) {
        return desk.screen.present(request(i), f.pattern, f.transfers.receiver());
    };
    REQUIRE(submit(1) == Status::ok);
    desk.poll();
    bool running = true;
    std::thread presenter([&] { running = desk.pump(); });
    video.entered.get_future().wait();
    f.pixels.fill(std::byte{0});
    for (unsigned i = 2; i <= 5; ++i) {
        CHECK(submit(i) == Status::ok);
        CHECK_FALSE(desk.poll());
    }
    CHECK(window->undrawn_strip_snapshots() == 3);
    close_with_pending_work(desk, f, video);
    video.resume.set_value();
    presenter.join();
    CHECK_FALSE(running);
    CHECK(video.before == 0x2a80e407U);
    CHECK(video.after == video.before);
    CHECK_FALSE(desk.pump());
    CHECK(video.releases == 1);
    CHECK(desk.poll());
    CHECK_FALSE(desk.poll());
    CHECK(f.transfers.count == 6);
    CHECK(f.keys.count == 1);
    CHECK(window->undrawn_strip_snapshots() == 4);
}

TEST_CASE("window close quit and failed draw each release video once") {
    for (auto type : {SDL_EVENT_WINDOW_CLOSE_REQUESTED, SDL_EVENT_QUIT, SDL_EVENT_FIRST}) {
        Fixture f;
        auto video = std::make_unique<Monitor>();
        auto window = std::make_unique<Window>(*video, panel);
        Desktop desk(f.clock, f.pool, panel, window.get());
        REQUIRE(desk.screen.present(request(1), f.pattern, f.transfers.receiver()) == Status::ok);
        desk.poll();
        video->succeeds = false;
        video->poll_on_release = &desk;
        SDL_Event event{};
        event.type = type;
        desk.event(event);
        desk.event(event);
        CHECK_FALSE(desk.pump());
        CHECK_FALSE(desk.pump());
        CHECK(video->draws == (type == SDL_EVENT_FIRST ? 1 : 0));
        CHECK(video->releases == 1);
        CHECK_FALSE(video->early_shutdown);
        CHECK(desk.poll());
        CHECK_FALSE(desk.poll());
    }
}

TEST_CASE("queued Escape survives a stall and keeps the original hold interval") {
    struct Queued final : Monitor {
        unsigned popped = 0;
        bool poll_event(SDL_Event &input, std::uint64_t &ticks_ns) noexcept override {
            if (popped == 2) {
                return false;
            }
            input = key_event(SDL_SCANCODE_ESCAPE, popped == 0);
            input.key.timestamp = popped == 0 ? 11'000'000'000ULL : 14'000'000'000ULL;
            ticks_ns = 15'000'000'000ULL;
            ++popped;
            return true;
        }
    } video;
    Fixture f;
    auto window = std::make_unique<Window>(video, panel);
    Desktop desk(f.clock, f.pool, panel, window.get());
    REQUIRE(desk.buttons.next(request(1, 1, 6000000), f.keys.receiver()) == Status::ok);
    f.clock.us = 5'000'000;
    desk.pump();
    desk.pump();
    CHECK(video.popped == 1);
    desk.poll();
    CHECK(f.keys.last.result.status == Status::ok);
    CHECK(f.keys.last.button == Button::primary);
    CHECK(f.keys.last.edge == ButtonEdge::pressed);
    CHECK(f.keys.last.observed_at.us == 1'000'000);
    desk.pump();
    CHECK(video.popped == 1);
    REQUIRE(desk.buttons.next(request(2, 1, 6000000), f.keys.receiver()) == Status::ok);
    desk.pump();
    desk.poll();
    CHECK(f.keys.count == 2);
    CHECK(f.keys.last.result.status == Status::ok);
    CHECK(f.keys.last.edge == ButtonEdge::released);
    CHECK(f.keys.last.observed_at.us == 4'000'000);
    desk.request_close();
    CHECK_FALSE(desk.pump());
    CHECK(desk.poll());
}

TEST_CASE("expose redraws the current snapshot without consuming a strip") {
    Fixture f;
    auto video = std::make_unique<Monitor>();
    auto window = std::make_unique<Window>(*video, panel);
    Desktop desk(f.clock, f.pool, panel, window.get());
    REQUIRE(desk.screen.present(request(1), f.pattern, f.transfers.receiver()) == Status::ok);
    desk.poll();
    CHECK(desk.pump());
    video->seen.pixels.assign(video->seen.pixels.size(), 0);
    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_EXPOSED;
    desk.event(event);
    CHECK(desk.pump());
    CHECK(desk.pump());
    CHECK(video->draws == 2);
    CHECK(video->seen.digest() == 0x2a80e407U);
    CHECK(window->undrawn_strip_snapshots() == 0);
    desk.request_close();
    CHECK_FALSE(desk.pump());
    CHECK(desk.poll());
}

TEST_CASE("undrawn snapshots count strips within one visual update") {
    Fixture f;
    auto video = std::make_unique<Monitor>();
    auto window = std::make_unique<Window>(*video, panel);
    Desktop desk(f.clock, f.pool, panel, window.get());
    for (unsigned row = 0; row < 24; ++row) {
        f.pattern.y = static_cast<std::uint16_t>(row * 2);
        REQUIRE(desk.screen.present(request(row + 1), f.pattern, f.transfers.receiver()) ==
                Status::ok);
        desk.poll();
    }
    CHECK(desk.pump());
    CHECK(video->draws == 1);
    CHECK(window->undrawn_strip_snapshots() == 23);
    desk.request_close();
    CHECK_FALSE(desk.pump());
    CHECK(desk.poll());
}

TEST_CASE("close from an owner callback requires a full drain pass") {
    Fixture f;
    Desktop desk(f.clock, f.pool, panel);
    Receiver<ButtonEvent> stop{&desk, [](void *context, const ButtonEvent &) noexcept {
                                   static_cast<Desktop *>(context)->request_close();
                               }};
    REQUIRE(desk.buttons.next(request(1), stop) == Status::ok);
    desk.buttons.key(Key::space, true);
    CHECK_FALSE(desk.poll());
    CHECK(desk.poll());
    CHECK_FALSE(desk.poll());
}

struct ConcurrentVideo final : Video {
    static constexpr unsigned updates = 128;
    unsigned keys = 0;
    unsigned draws = 0;
    std::uint16_t last = 0;
    bool ordered = true;

    bool poll_event(SDL_Event &input, std::uint64_t &ticks_ns) noexcept override {
        if (keys == updates) {
            return false;
        }
        input = key_event(SDL_SCANCODE_UP, (++keys % 2) != 0);
        ticks_ns = 0;
        return true;
    }
    bool draw(const Frame &frame) noexcept override {
        const auto first = frame.pixels[static_cast<std::size_t>(238 * frame.width + 294)];
        ordered = ordered && first > last && frame.pixels.back() == first;
        last = first;
        ++draws;
        return true;
    }
    void release() noexcept override {}
};

TEST_CASE("concurrent draws and button reads preserve strip and edge order") {
    Fixture f;
    ConcurrentVideo video;
    auto window = std::make_unique<Window>(video, panel);
    Desktop desk(f.clock, f.pool, panel, window.get());
    REQUIRE(desk.buttons.next(request(1), f.keys.receiver()) == Status::ok);
    std::atomic<bool> done{false};
    std::thread presenter([&] {
        while (!done.load()) {
            desk.pump();
        }
        desk.pump();
    });
    for (std::uint16_t i = 1; i <= video.updates; ++i) {
        std::memcpy(f.pixels.data() + 16, &i, sizeof(i));
        std::memcpy(f.pixels.data() + 25, &i, sizeof(i));
        CHECK(desk.screen.present(request(i), f.pattern, f.transfers.receiver()) == Status::ok);
        do {
            desk.poll();
        } while (f.keys.count < i);
        CHECK(f.keys.last.result.status == Status::ok);
        CHECK(f.keys.last.edge == (i % 2 ? ButtonEdge::pressed : ButtonEdge::released));
        if (i < video.updates) {
            CHECK(desk.buttons.next(request(i + 1U), f.keys.receiver()) == Status::ok);
        }
    }
    done.store(true);
    presenter.join();
    CHECK(video.ordered);
    CHECK(video.last == video.updates);
    CHECK(video.draws + window->undrawn_strip_snapshots() == video.updates);
    desk.request_close();
    CHECK_FALSE(desk.pump());
    CHECK(desk.poll());
}
