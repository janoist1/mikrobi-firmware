#include <doctest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "mikrobi/app/remote_voice.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

namespace {
using namespace mikrobi;
using audio::CaptureStatus;
using hal::Status;
using namespace std::chrono_literals;

struct WallTime final : hal::MonotonicClock {
    hal::MonotonicTime now() const noexcept override {
        return {static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                               std::chrono::steady_clock::now().time_since_epoch())
                                               .count())};
    }
};

// Counting semaphores, like the notifications of the board.
struct Bell {
    std::mutex mutex;
    std::condition_variable changed;
    bool rung = false;
    void ring() {
        const std::lock_guard lock(mutex);
        rung = true;
        changed.notify_one();
    }
    void wait(std::uint32_t us) {
        std::unique_lock lock(mutex);
        changed.wait_for(lock, std::chrono::microseconds(us), [this] { return rung; });
        rung = false;
    }
};
struct Pair final : app::Bells {
    Bell audio, caller;
    void ring_audio() noexcept override { audio.ring(); }
    void ring_caller() noexcept override { caller.ring(); }
    void await_audio(std::uint32_t limit_us) noexcept override { caller.wait(limit_us); }
};

// Plain members on purpose: ThreadSanitizer sees every access without a hand-over.
struct Script final : app::Voice {
    int calls = 0;
    std::uint32_t packets = 0;
    std::uint64_t mark = 0;
    Status next = Status::ok;
    std::atomic<bool> hang{false};
    bool uploading = false;
    std::optional<cues::Cue> cued;

    void stall() {
        while (hang) {
            std::this_thread::sleep_for(1ms);
        }
    }
    bool configure(const app::Format &format) noexcept override { return format.down_ms == 60; }
    Status poll() noexcept override { return std::exchange(next, Status::ok); }
    void follow(diag::Attempt) noexcept override {}
    std::uint64_t heard() const noexcept override { return 1000U + static_cast<unsigned>(calls); }
    void arm(std::uint64_t at) noexcept override { mark = at; }
    void arm_resume() noexcept override { mark = 1; }
    std::optional<wire::Count> open() noexcept override {
        uploading = true;
        return static_cast<wire::Count>(mark);
    }
    bool deaf() const noexcept override { return false; }
    void upload(wire::Count) noexcept override {}
    void cue(cues::Cue what) noexcept override { cued = what; }
    CaptureStatus encode(app::Upload &out) noexcept override {
        ++calls;
        stall();
        out.size = 3;
        out.bytes[0] = static_cast<char>(packets++);
        return CaptureStatus::ok;
    }
    void finish() noexcept override {}
    bool finished() const noexcept override { return false; }
    wire::MediaEnd uploaded() const noexcept override { return {packets, packets * 320}; }
    app::Level level() const noexcept override { return {packets, packets / 2, 1}; }
    void close_upload() noexcept override { uploading = false; }
    Status begin(wire::Count) noexcept override {
        MIKROBI_REQUIRE(!uploading);
        return Status::ok;
    }
    Status packet(const wire::Header &header, wire::Text payload) noexcept override {
        return payload.size() == header.seq ? Status::ok : Status::invalid;
    }
    Status end(wire::MediaEnd boundary) noexcept override {
        return boundary.packets == 7 ? Status::ok : Status::invalid;
    }
    bool full() const noexcept override { return false; }
    bool sounding() const noexcept override { return true; }
    std::optional<wire::Playout> report() noexcept override {
        return wire::Playout{1, 2, 3, 4, true};
    }
    Muted mute(wire::Count reported, std::uint64_t) noexcept override {
        return {reported + 1, true};
    }
};

struct Tasks {
    WallTime clock;
    Pair bells;
    app::RemoteVoice remote{bells, clock};
    Script voice;
    std::atomic<bool> running{true};
    std::thread audio{[this] {
        while (running) {
            bells.audio.wait(10'000);
            remote.serve(voice);
        }
    }};
    ~Tasks() {
        voice.hang = false;
        running = false;
        audio.join();
    }
};
} // namespace

TEST_CASE("every call crosses to the audio task and back") {
    Tasks tasks;
    auto &remote = tasks.remote;
    CHECK(remote.configure({20, 60, 512}));
    CHECK_FALSE(remote.configure({20, 20, 512}));
    remote.arm(77);
    CHECK(remote.open() == 77U);
    remote.upload(1);
    app::Upload out;
    for (int i = 0; i < 2000; ++i) {
        REQUIRE(remote.encode(out) == CaptureStatus::ok);
        REQUIRE(out.size == 3);
        REQUIRE(out.bytes[0] == static_cast<char>(i));
        REQUIRE(remote.uploaded().packets == static_cast<wire::Count>(i + 1));
        REQUIRE(remote.level().peak == static_cast<std::uint32_t>(i + 1));
        REQUIRE(remote.poll() == Status::ok);
    }
    CHECK(remote.heard() == 3000);
    remote.finish();
    remote.close_upload();
    CHECK(remote.begin(2) == Status::ok);
    wire::Header header;
    header.seq = 5;
    CHECK(remote.packet(header, "12345") == Status::ok);
    CHECK(remote.packet(header, "1234") == Status::invalid);
    CHECK(remote.packet(header, std::string(4000, 'x')) == Status::invalid);
    CHECK(remote.end({7, 0}) == Status::ok);
    CHECK(remote.sounding());
    CHECK(remote.report()->played == 2);
    CHECK(remote.mute(9, 0).played == 10);
    remote.cue(cues::Cue::sorry);
    CHECK(tasks.voice.cued == cues::Cue::sorry);
    CHECK(remote.timeouts() == 0);
}

TEST_CASE("a call that hangs fails in time, and its late answer reaches nobody") {
    Tasks tasks;
    auto &remote = tasks.remote;
    remote.arm(5);
    REQUIRE(remote.open() == 5U);
    tasks.voice.hang = true;
    app::Upload out;
    const auto start = tasks.clock.now().us;
    CHECK(remote.encode(out) == CaptureStatus::invalid);
    const auto passed = tasks.clock.now().us - start;
    CHECK_FALSE(passed < app::RemoteVoice::limit_us);
    CHECK(passed < 20 * app::RemoteVoice::limit_us); // Of a busy test machine.
    // While it still runs, nobody touches the block, and every call fails at once.
    CHECK(remote.poll() == Status::io_error);
    CHECK_FALSE(remote.mute(3, 0).in_time);
    CHECK(remote.mute(3, 0).played == 3);
    remote.close_upload();
    CHECK(remote.begin(2) == Status::io_error); // The microphone may still be open.
    CHECK_FALSE(remote.open().has_value());
    CHECK(remote.timeouts() == 5);
    tasks.voice.hang = false;
    while (remote.poll() != Status::ok) {
        std::this_thread::sleep_for(1ms);
    }
    CHECK(remote.encode(out) == CaptureStatus::invalid); // It has lost a packet.
    remote.close_upload();
    CHECK(remote.begin(2) == Status::ok);
}

TEST_CASE("a capture that was never armed does not open") {
    WallTime clock;
    Pair bells;
    app::RemoteVoice remote{bells, clock}; // Nobody serves it.
    remote.arm(1);
    CHECK(remote.timeouts() == 1);
    CHECK_FALSE(remote.open().has_value());
    CHECK(remote.timeouts() == 1); // It did not even ask.
}

TEST_CASE("a playback failure waits for the caller, but not for the next reply") {
    WallTime clock;
    Pair bells;
    app::RemoteVoice remote{bells, clock};
    Script voice;
    voice.next = Status::timed_out;
    remote.serve(voice);
    remote.serve(voice);
    std::thread caller{[&] {
        CHECK(remote.poll() == Status::timed_out);
        CHECK(remote.poll() == Status::ok);
    }};
    for (int i = 0; i < 2; ++i) {
        bells.audio.wait(1'000'000);
        remote.serve(voice);
    }
    caller.join();
    voice.next = Status::io_error;
    remote.serve(voice);
    std::thread next{[&] {
        CHECK(remote.begin(4) == Status::ok);
        CHECK(remote.poll() == Status::ok);
    }};
    for (int i = 0; i < 2; ++i) {
        bells.audio.wait(1'000'000);
        remote.serve(voice);
    }
    next.join();
}
