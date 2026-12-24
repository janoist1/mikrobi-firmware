#include <doctest.h>

#include <algorithm>
#include <vector>

#include "FW-011/fakes.hpp"
#include "allocation.hpp"
#include "mikrobi/audio/playout.hpp"
#include "mikrobi/ports/absent.hpp"
#include "mikrobi/ports/board_audio.hpp"

namespace {
using namespace mikrobi;
using namespace mikrobi::test;
using hal::Status;

constexpr std::uint32_t slot_bytes = 480;
constexpr hal::Deadline never{{UINT64_MAX}};

struct ChipClock final : hal::MonotonicClock {
    explicit ChipClock(const Chip &chip) : chip_(chip) {}
    hal::MonotonicTime now() const noexcept override { return {chip_.time}; }
    const Chip &chip_;
};

template <class Event> struct Inbox {
    std::vector<Event> events;
    Inbox() { events.reserve(4096); }
    hal::Receiver<Event> receiver() {
        return {this, [](void *self, const Event &event) noexcept {
                    static_cast<Inbox *>(self)->events.push_back(event);
                }};
    }
    Status status(std::size_t i) const { return events.at(i).transfer.result.status; }
};

// The audio task of the board: one wait on the I2S port, one poll of both ports.
struct Desk {
    Rig rig;
    ChipClock clock{rig.chip};
    ports::BoardSound sound{rig.duplex, clock};
    Inbox<hal::CapturedAudio> heard;
    Inbox<hal::PlayedAudio> played;
    std::uint64_t position = 0;

    Desk() { REQUIRE(rig.start()); }
    ~Desk() {
        sound.capture().cancel({UINT64_MAX - 1});
        sound.playback().cancel({UINT64_MAX - 1});
        poll();
    }
    void poll() {
        sound.capture().poll();
        sound.playback().poll();
    }
    void run(unsigned blocks) {
        for (unsigned i = 0; i < blocks; ++i) {
            rig.i2s.run_blocks(1);
            poll();
        }
    }
    Status listen(std::uint64_t generation, std::uint64_t sequence, std::uint16_t slot,
                  hal::Deadline deadline = never) {
        return sound.capture().capture({{{generation}, sequence}, deadline},
                                       {{1, slot}, slot_bytes}, {24000}, heard.receiver());
    }
    Status say(std::uint64_t generation, std::uint64_t sequence, std::uint16_t slot,
               std::uint32_t frames = 240, hal::Deadline deadline = never) {
        const hal::BufferHandle handle{1, static_cast<std::uint16_t>(4 + slot)};
        if (sequence == 1) {
            position = 0;
        }
        sound.samples(handle) = tone(static_cast<std::int16_t>(1000 * sequence));
        const auto status = sound.playback().play(
            {{{generation}, sequence}, deadline},
            {{handle, frames * 2}, {position}, {frames}, {24000}}, played.receiver());
        position += status == Status::ok ? frames : 0;
        return status;
    }
};
} // namespace

TEST_CASE("capture returns every slot once, in order, with positions from zero") {
    Desk desk;
    for (std::uint16_t slot = 0; slot < 4; ++slot) {
        REQUIRE(desk.listen(1, slot + 1U, slot) == Status::ok);
    }
    CHECK(desk.listen(1, 5, 0) == Status::invalid); // Still lent.
    desk.run(6);
    REQUIRE(desk.heard.events.size() == 4);
    for (std::uint16_t i = 0; i < 4; ++i) {
        const auto &event = desk.heard.events[i];
        CHECK(event.transfer.result.operation.sequence == i + 1U);
        CHECK(event.transfer.result.status == Status::ok);
        CHECK(event.transfer.buffer.slot == i);
        CHECK(event.transfer.bytes == slot_bytes);
        CHECK(event.first.value == i * 240U);
        const auto &pcm = desk.sound.samples({1, i});
        CHECK(pcm[239] == static_cast<std::int16_t>(pcm[0] + 239));
    }
    CHECK(desk.sound.capturing());
}

TEST_CASE("capture positions jump over blocks that nobody took in time") {
    Desk desk;
    REQUIRE(desk.listen(1, 1, 0) == Status::ok);
    desk.run(1);
    REQUIRE(desk.heard.events.size() == 1);
    desk.rig.i2s.run_blocks(10); // Longer than the DMA ring.
    REQUIRE(desk.listen(1, 2, 0) == Status::ok);
    desk.poll();
    REQUIRE(desk.heard.events.size() == 2);
    CHECK(desk.heard.events[1].first.value > 240);
    CHECK(desk.heard.events[1].first.value % 240 == 0);
}

TEST_CASE("cancelled, due and failed captures end once and give the slot back") {
    Desk desk;
    REQUIRE(desk.listen(1, 1, 0) == Status::ok);
    REQUIRE(desk.listen(1, 2, 1, {{desk.rig.chip.time + 1}}) == Status::ok);
    desk.sound.capture().cancel({1});
    CHECK(desk.heard.events.empty()); // Only poll may call back.
    CHECK(desk.listen(1, 3, 2) == Status::stale);
    CHECK(desk.listen(2, 1, 2) == Status::busy);
    desk.run(1);
    REQUIRE(desk.heard.events.size() == 2);
    CHECK(desk.heard.status(0) == Status::cancelled);
    CHECK(desk.heard.events[0].transfer.bytes == 0);
    CHECK(desk.sound.capture_idle());

    // The deadline counts at equality, even if a block is there.
    REQUIRE(desk.listen(2, 1, 0, {{desk.rig.chip.time + 10'000}}) == Status::ok);
    desk.rig.chip.time += 10'000;
    desk.poll();
    REQUIRE(desk.heard.events.size() == 3);
    CHECK(desk.heard.status(2) == Status::timed_out);
    CHECK(desk.heard.events[2].frames.value == 0);

    // The transfer stands still.
    REQUIRE(desk.listen(2, 2, 0) == Status::ok);
    REQUIRE(desk.listen(2, 3, 1) == Status::ok);
    desk.rig.i2s.rx_dead = true;
    for (int i = 0; i < 12 && desk.heard.events.size() < 5; ++i) {
        desk.run(1);
    }
    REQUIRE(desk.heard.events.size() == 5);
    CHECK(desk.heard.status(3) != Status::cancelled);
    CHECK(desk.heard.status(4) == Status::io_error);
    CHECK(desk.sound.capture_idle());
    CHECK(desk.listen(3, 1, 0) == Status::unavailable);
}

TEST_CASE("playback completes each block when the DMA has sent it") {
    Desk desk;
    for (std::uint16_t slot = 0; slot < 7; ++slot) {
        REQUIRE(desk.say(1, slot + 1U, slot) == Status::ok);
    }
    CHECK(desk.sound.playback().play({{{1}, 8}, never},
                                     {{{1, 4}, slot_bytes}, {7 * 240}, {240}, {24000}},
                                     desk.played.receiver()) == Status::invalid); // Still lent.
    CHECK(desk.sound.accepted() == 7 * 240);
    desk.poll();
    CHECK(desk.played.events.empty());
    desk.sound.seal();
    const auto underruns = desk.sound.underruns();
    for (int i = 0; i < 20 && !desk.sound.idle(); ++i) {
        desk.run(1);
    }
    REQUIRE(desk.played.events.size() == 7);
    for (std::uint16_t i = 0; i < 7; ++i) {
        CHECK(desk.played.status(i) == Status::ok);
        CHECK(desk.played.events[i].rendered.value == 240);
        CHECK(desk.played.events[i].transfer.buffer.slot == 4 + i);
    }
    CHECK(desk.sound.idle());
    CHECK(desk.sound.written() == 7 * 240);
    CHECK(desk.sound.underruns() == underruns);
    // Every sample left the DMA, in order and without a hole.
    const auto heard = desk.rig.heard();
    const auto begin = std::find(heard.begin(), heard.end(), std::int16_t{1000});
    REQUIRE(heard.end() - begin >= 7 * 240);
    for (int i = 0; i < 7 * 240; ++i) {
        REQUIRE(begin[i] == static_cast<std::int16_t>(1000 * (i / 240 + 1) + i % 240));
    }
}

TEST_CASE("a cancelled reply gives its loans back at once and counts what will still sound") {
    Desk desk;
    for (std::uint16_t slot = 0; slot < 6; ++slot) {
        REQUIRE(desk.say(1, slot + 1U, slot) == Status::ok);
    }
    desk.run(2);
    const auto finished = desk.played.events.size();
    desk.sound.playback().cancel({1});
    CHECK(desk.played.events.size() == finished);
    CHECK_FALSE(desk.sound.idle());
    desk.sound.playback().poll(); // No time passes.
    REQUIRE(desk.played.events.size() == 6);
    CHECK(desk.sound.idle());
    std::uint64_t rendered = 0;
    for (std::size_t i = 0; i < 6; ++i) {
        rendered += desk.played.events[i].rendered.value;
        CHECK(desk.played.events[i].transfer.bytes == desk.played.events[i].rendered.value * 2);
        CHECK(desk.played.status(i) == (i < finished ? Status::ok : Status::cancelled));
    }
    CHECK(desk.played.events[5].rendered.value == 0);

    // The next stream may start before the driver has let go of the old one.
    REQUIRE(desk.say(2, 1, 0, 100) == Status::ok);
    for (int i = 0; i < 20 && !desk.sound.idle(); ++i) {
        desk.run(1);
    }
    REQUIRE(desk.played.events.size() == 7);
    CHECK(desk.played.status(6) == Status::ok);
    CHECK(desk.played.events[6].rendered.value == 100);

    // The DMA sent as many samples of the old stream as the results said, and all of the new one.
    const auto heard = desk.rig.heard();
    const auto silent = std::count(heard.begin(), heard.end(), std::int16_t{0});
    CHECK(heard.size() - static_cast<std::size_t>(silent) == rendered + 100);
}

TEST_CASE("a late block takes the whole stream along, but only once") {
    Desk desk;
    REQUIRE(desk.say(1, 1, 0) == Status::ok);
    REQUIRE(desk.say(1, 2, 1, 240, {{desk.rig.chip.time + 15'000}}) == Status::ok);
    REQUIRE(desk.say(1, 3, 2) == Status::ok);
    for (int i = 0; i < 10 && desk.played.events.size() < 3; ++i) {
        desk.run(1);
    }
    REQUIRE(desk.played.events.size() == 3);
    CHECK(desk.played.status(1) == Status::timed_out);
    CHECK(desk.played.status(2) == Status::io_error);
    desk.run(8);
    CHECK(desk.played.events.size() == 3);
    CHECK(desk.sound.idle());
}

TEST_CASE("a copy that the DMA overtakes is repeated and does not end the stream") {
    Desk desk;
    REQUIRE(desk.say(1, 1, 0) == Status::ok);
    desk.rig.i2s.read_cost = 12'000;
    desk.poll();
    desk.rig.i2s.read_cost = 0;
    REQUIRE(desk.rig.duplex.playback().counts().late == 1);
    CHECK(desk.played.events.empty());
    REQUIRE(desk.say(1, 2, 1, 120) == Status::ok);
    desk.run(14);
    REQUIRE(desk.played.events.size() == 2);
    for (std::size_t i = 0; i < 2; ++i) {
        CHECK(desk.played.status(i) == Status::ok);
        CHECK(desk.played.events[i].rendered.value == (i == 0 ? 240 : 120));
    }
    CHECK(desk.sound.idle());
}

TEST_CASE("only samples of the reply count as consumed, once their block is sent") {
    Desk desk;
    desk.run(3);
    REQUIRE(desk.rig.duplex.playback().sent() > 0);
    CHECK(desk.sound.consumed() == 0); // Silence so far.
    REQUIRE(desk.say(1, 1, 0) == Status::ok);
    desk.poll();
    while (desk.played.events.empty()) {
        CHECK(desk.sound.consumed() == 0);
        desk.run(1);
    }
    CHECK(desk.sound.consumed() == 240);

    // Every copy comes too late, so only silence goes out.
    REQUIRE(desk.say(1, 2, 1) == Status::ok);
    const auto sent = desk.rig.duplex.playback().sent();
    desk.rig.i2s.read_cost = 12'000;
    for (int i = 0; i < 20; ++i) {
        desk.sound.playback().poll();
    }
    desk.rig.i2s.read_cost = 0;
    CHECK(desk.rig.duplex.playback().counts().late > 5);
    CHECK(desk.rig.duplex.playback().sent() > sent + 5 * 240);
    CHECK(desk.sound.consumed() == 240);
}

TEST_CASE("a reply whose every block comes too late ends after one second") {
    // Time passes only inside the poll of the port, so each of its copies takes too long.
    struct Late final : hal::AudioPlayback, opus::Meter {
        explicit Late(Desk &owner) : desk(owner) {}
        Status play(hal::Request request, hal::AudioBlock block,
                    hal::Receiver<hal::PlayedAudio> receiver) noexcept override {
            return desk.sound.playback().play(request, block, receiver);
        }
        void poll() noexcept override {
            desk.rig.i2s.read_cost = 12'000;
            desk.sound.playback().poll();
            desk.rig.i2s.read_cost = 0;
        }
        void cancel(hal::Generation through) noexcept override {
            desk.sound.playback().cancel(through);
        }
        opus::Usage read() const noexcept override { return {}; }
        Desk &desk;
    };
    Desk desk;
    Late port{desk};
    opus::Storage storage;
    opus::Codec codec{storage, desk.clock, port, {20, 20}};
    audio::Playout player{codec, 20, desk.clock, port, desk.sound, {1, 4}};
    const audio::PlaybackStream stream{{1}, 2};
    REQUIRE(player.begin(stream) == Status::ok);
    for (wire::Count i = 0; i < 4; ++i) {
        REQUIRE(player.packet(stream.generation, {stream.id, i, 480 * i, false}, {{0x08}, 1}) ==
                Status::ok);
    }
    const auto start = desk.rig.chip.time;
    auto status = Status::ok;
    while (status == Status::ok && desk.rig.chip.time - start < 3'000'000) {
        desk.rig.i2s.run_blocks(1);
        status = player.poll();
    }
    CHECK(status == Status::timed_out);
    CHECK(desk.rig.chip.time - start < 1'200'000);
    CHECK(desk.rig.duplex.playback().counts().late > 5);
}

TEST_CASE("a dead speaker ends all blocks, and the port refuses new ones") {
    Desk desk;
    for (std::uint16_t slot = 0; slot < 5; ++slot) {
        REQUIRE(desk.say(1, slot + 1U, slot) == Status::ok);
    }
    desk.run(1);
    desk.rig.i2s.tx_dead = true;
    desk.run(12);
    REQUIRE(desk.played.events.size() == 5);
    CHECK(desk.played.status(4) == Status::io_error);
    CHECK(desk.sound.idle());
    CHECK(desk.say(2, 1, 0) == Status::unavailable);

    desk.rig.i2s.tx_dead = false;
    desk.rig.duplex.stop();
    REQUIRE(desk.rig.start());
    CHECK(desk.say(2, 1, 0, 50) == Status::ok);
    desk.run(8);
    CHECK(desk.played.status(5) == Status::ok);
}

TEST_CASE("audio requests that break the contract stay with the caller") {
    Desk desk;
    const hal::Request request{{{1}, 1}, never};
    auto &capture = desk.sound.capture();
    CHECK(capture.capture(request, {{1, 0}, slot_bytes}, {16000}, desk.heard.receiver()) ==
          Status::unsupported);
    CHECK(capture.capture(request, {{1, 0}, 320}, {24000}, desk.heard.receiver()) ==
          Status::invalid);
    CHECK(desk.listen(0, 1, 0) == Status::invalid);
    CHECK(desk.listen(1, 1, 0, {{desk.rig.chip.time}}) == Status::timed_out);
    auto &playback = desk.sound.playback();
    CHECK(playback.play(request, {{{1, 4}, 480}, {0}, {240}, {16000}}, desk.played.receiver()) ==
          Status::unsupported);
    CHECK(playback.play(request, {{{1, 4}, 480}, {0}, {200}, {24000}}, desk.played.receiver()) ==
          Status::invalid);
    CHECK(playback.play(request, {{{1, 4}, 480}, {240}, {240}, {24000}}, desk.played.receiver()) ==
          Status::invalid);
    desk.run(3);
    CHECK(desk.heard.events.empty());
    CHECK(desk.played.events.empty());
}

TEST_CASE("the loudness is that of the block that the speaker sends, and zero without one") {
    Desk desk;
    const auto &heard = desk.rig.i2s.heard;
    CHECK(desk.sound.loudness() == 0);
    for (std::uint16_t slot = 0; slot < 4; ++slot) { // Each one louder, all of them wait at once.
        REQUIRE(desk.say(1, slot + 1U, slot) == Status::ok);
    }
    CHECK(desk.sound.loudness() == 0); // Accepted is not played.
    int blocks = 0;
    for (int i = 0; i < 10; ++i) {
        desk.run(1);
        const int level = desk.sound.loudness();
        const int sent = audio::loudness(heard.data() + heard.size() - 240, 240);
        if (sent != 0) {
            CHECK(level == sent);
            ++blocks;
        }
    }
    CHECK(blocks == 4);
    CHECK(desk.sound.loudness() == 0); // It ran dry.
    REQUIRE(desk.say(1, 5, 0) == Status::ok);
    desk.run(1);
    CHECK(desk.sound.loudness() != 0);
    desk.sound.playback().cancel({1});
    CHECK(desk.sound.loudness() == 0);
}

TEST_CASE("the loudness follows the ear and not the amplitude") {
    std::array<std::int16_t, 240> pcm{};
    const auto of = [&pcm](int value) {
        for (std::size_t i = 0; i < pcm.size(); ++i) {
            pcm[i] = static_cast<std::int16_t>(i % 2 == 0 ? value : -value);
        }
        return int{audio::loudness(pcm.data(), pcm.size())};
    };
    CHECK(of(0) == 0);
    CHECK(of(127) == 0); // The noise of a pause.
    CHECK(of(256) == 51);
    CHECK(of(512) == 102); // Twice the amplitude is one more step.
    CHECK(of(1024) == 153);
    CHECK(of(4096) == 255);
    CHECK(of(32767) == 255);
    pcm.fill(INT16_MIN);
    CHECK(audio::loudness(pcm.data(), pcm.size()) == 255);
    CHECK(audio::loudness(pcm.data(), 0) == 0);
}

TEST_CASE("the steady audio ports allocate nothing") {
    Desk desk;
    for (std::uint16_t slot = 0; slot < 4; ++slot) {
        REQUIRE(desk.listen(1, slot + 1U, slot) == Status::ok);
        REQUIRE(desk.say(1, slot + 1U, slot) == Status::ok);
    }
    desk.rig.i2s.heard.reserve(1U << 20U);
    std::size_t heard = 0;
    std::size_t played = 0;
    const auto before = allocation_count();
    for (int i = 0; i < 200; ++i) {
        desk.run(1);
        for (; heard < desk.heard.events.size(); ++heard) {
            desk.listen(1, heard + 5, desk.heard.events[heard].transfer.buffer.slot);
        }
        for (; played < desk.played.events.size(); ++played) {
            const auto slot = desk.played.events[played].transfer.buffer.slot;
            desk.say(1, played + 5, static_cast<std::uint16_t>(slot - 4));
        }
    }
    CHECK(allocation_count() == before);
    CHECK(desk.heard.events.size() > 150);
    CHECK(desk.played.events.size() > 150);
}

TEST_CASE("a board without a wake detector says so for every block") {
    ports::AbsentWake wake;
    ports::AbsentStorage storage;
    int calls = 0;
    const auto count = [](void *context, const auto &) noexcept { ++*static_cast<int *>(context); };
    const hal::Request request{{{1}, 1}, never};
    CHECK(wake.infer(request, {{1, 0}, 320}, {0}, {16000}, {&calls, count}) == Status::unavailable);
    CHECK(storage.read_record(request, {1}, {{1, 0}, 4}, {&calls, count}) == Status::unavailable);
    CHECK(storage.write_record(request, {1}, {{1, 0}, 4}, {&calls, count}) == Status::unavailable);
    CHECK(storage.read_flash(request, 0, {{1, 0}, 4}, {&calls, count}) == Status::unavailable);
    CHECK(storage.program_flash(request, 0, {{1, 0}, 4}, {&calls, count}) == Status::unavailable);
    CHECK(storage.erase_flash(request, {0, 4096}, {&calls, count}) == Status::unavailable);
    wake.poll();
    storage.poll();
    CHECK(calls == 0);
}
