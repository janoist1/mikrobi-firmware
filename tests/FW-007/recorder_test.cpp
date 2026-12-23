#include <doctest.h>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/diagnostics/journal.hpp"

using namespace mikrobi::diag;
using mikrobi::hal::MonotonicTime;

static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

TEST_CASE("a turn keeps the first time of each event and the last end of speech") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{1000});
    recorder.mark(turn, Event::first_pcm_submitted, MonotonicTime{9000});
    recorder.mark(turn, Event::first_pcm_submitted, MonotonicTime{8000}); // From the other core.
    recorder.mark(turn, Event::first_pcm_submitted, MonotonicTime{8500});
    recorder.mark(turn, Event::vad_started, MonotonicTime{2000});
    recorder.mark(turn, Event::vad_ended, MonotonicTime{3000});
    recorder.mark(turn, Event::vad_started, MonotonicTime{4000});
    journal.poll(recorder);
    REQUIRE(journal.size() == 1);
    CHECK(journal[0].at_us(Event::wake_detected) == 1000);
    CHECK(journal[0].at_us(Event::first_pcm_submitted) == 8000);
    CHECK(journal[0].at_us(Event::vad_started) == 2000);
    CHECK_FALSE(journal[0].at_us(Event::vad_ended)); // The user went on.
    CHECK_FALSE(journal[0].at_us(Event::tx_progress));
    CHECK_FALSE(journal[0].outcome);

    recorder.mark(turn, Event::vad_ended, MonotonicTime{5000});
    recorder.endpoint(turn, MonotonicTime{5050});
    recorder.queue_age(turn, 70, MonotonicTime{5100});
    recorder.queue_age(turn, 90, MonotonicTime{5200});
    recorder.queue_age(turn, 80, MonotonicTime{5300});
    recorder.finish(turn, Outcome::ok);
    recorder.mark(turn, Event::playback_drained, MonotonicTime{9900}); // After the end is fine.
    journal.poll(recorder);
    CHECK(journal[0].at_us(Event::vad_ended) == 5000);
    CHECK(journal[0].at_us(Event::queue_sampled) == 5200);
    CHECK(journal[0].queue_age_us == 90);
    CHECK(journal[0].at_us(Event::playback_drained) == 9900);
    CHECK(journal[0].outcome == Outcome::ok);
    CHECK_FALSE(journal[0].incomplete);
}

TEST_CASE("a late callback counts for its own turn") {
    Slots slots;
    Recorder recorder{&slots};
    recorder.watch(Count::stale_outputs);
    Journal journal;
    const auto first = recorder.begin(Origin::button, MonotonicTime{10});
    recorder.finish(first, Outcome::cancelled);
    const auto second = recorder.begin(Origin::resume, MonotonicTime{20});
    recorder.mark(first, Event::abort_output_dropped, MonotonicTime{30});
    recorder.count(first, Count::stale_outputs);
    recorder.mark(Attempt{}, Event::tx_progress, MonotonicTime{40});
    journal.poll(recorder);
    REQUIRE(journal.size() == 2);
    CHECK(first.value != second.value);
    CHECK(journal[0].at_us(Event::abort_output_dropped) == 30);
    CHECK(journal[0].counts[static_cast<std::size_t>(Count::stale_outputs)] == 1);
    CHECK_FALSE(journal[1].at_us(Event::abort_output_dropped));
    CHECK(journal[1].counts[static_cast<std::size_t>(Count::stale_outputs)] == 0);
    CHECK(journal.unmatched() == 1);
    CHECK_FALSE(journal[1].counts[static_cast<std::size_t>(Count::drops)]); // Nobody watches it.
}

TEST_CASE("a full recorder counts each lost entry and marks every turn it can concern") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    const auto before = recorder.begin(Origin::wake, MonotonicTime{1});
    recorder.finish(before, Outcome::ok);
    journal.poll(recorder);

    const auto turn = recorder.begin(Origin::wake, MonotonicTime{2}); // Two entries.
    for (std::uint32_t i = 2; i < slot_count; ++i) {
        recorder.mark(turn, Event::listen_started, MonotonicTime{i});
    }
    CHECK(recorder.lost() == 0);
    recorder.mark(turn, Event::first_uplink_write, MonotonicTime{100});
    recorder.count(turn, Count::underruns);
    CHECK(recorder.lost() == 2);
    CHECK(recorder.total(Count::underruns) == 1); // The total does not depend on the slots.

    journal.poll(recorder);
    recorder.finish(turn, Outcome::ok);
    const auto after = recorder.begin(Origin::wake, MonotonicTime{200});
    recorder.finish(after, Outcome::ok);
    journal.poll(recorder);
    REQUIRE(journal.size() == 3);
    CHECK(journal[0].incomplete); // Finished, but one of its callbacks could still be late.
    CHECK(journal[1].incomplete);
    CHECK_FALSE(journal[2].incomplete);
}

TEST_CASE("a loss shows when the end of the turn arrives in the same poll") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{2});
    for (std::uint32_t i = 2; i <= slot_count; ++i) {
        recorder.mark(turn, Event::listen_started, MonotonicTime{i});
    }
    CHECK(recorder.lost() == 1);
    Entry entry;
    REQUIRE(recorder.take(entry)); // The reader just freed one slot, and the end takes it.
    recorder.finish(turn, Outcome::ok);
    // Replay the beginning for the journal.
    Slots other;
    Recorder replay{&other};
    replay.begin(Origin::wake, MonotonicTime{2});
    journal.poll(replay);
    journal.poll(recorder);
    CHECK(journal[0].outcome == Outcome::ok);
    CHECK(journal[0].incomplete);
}

TEST_CASE("a late entry that is lost after the end leaves no false zero") {
    Slots slots;
    Recorder recorder{&slots};
    recorder.watch(Count::stale_outputs);
    Journal journal;
    const auto old = recorder.begin(Origin::wake, MonotonicTime{1});
    recorder.finish(old, Outcome::cancelled);
    journal.poll(recorder);
    CHECK_FALSE(journal[0].incomplete);
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{2});
    for (std::uint32_t i = 2; i < slot_count; ++i) {
        recorder.mark(turn, Event::listen_started, MonotonicTime{3});
    }
    recorder.count(old, Count::stale_outputs);
    CHECK(recorder.lost() == 1);
    journal.poll(recorder);
    CHECK(journal[0].incomplete);
}

TEST_CASE("noise after the endpoint does not move the end of speech") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{1});
    const auto voice = [&](std::uint64_t start, std::uint64_t end) {
        recorder.mark(turn, Event::vad_started, MonotonicTime{start});
        recorder.mark(turn, Event::vad_ended, MonotonicTime{end});
    };
    voice(500'000, 900'000); // A pause of the user.
    voice(1'200'000, 2'000'000);
    SUBCASE("in order") {
        recorder.endpoint(turn, MonotonicTime{2'800'000});
        voice(3'500'000, 3'900'000);
    }
    SUBCASE("overtaken by the noise") {
        voice(3'500'000, 3'900'000);
        recorder.endpoint(turn, MonotonicTime{2'800'000});
    }
    recorder.mark(turn, Event::tx_progress, MonotonicTime{4'000'000});
    recorder.endpoint(turn, MonotonicTime{5'000'000}); // The first one counts.
    journal.poll(recorder);
    const auto latency = [&] {
        return *journal[0].at_us(Event::tx_progress) - *journal[0].at_us(Event::vad_ended);
    };
    REQUIRE(journal[0].at_us(Event::vad_ended));
    CHECK(latency() == 2'000'000);
    for (std::uint32_t i = 0; i < 10; ++i) { // The reply itself, and an open start at the end.
        voice(4'500'000 + i * 10'000, 4'505'000 + i * 10'000);
    }
    recorder.mark(turn, Event::vad_started, MonotonicTime{5'000'000});
    journal.poll(recorder);
    REQUIRE(journal[0].at_us(Event::vad_ended));
    CHECK(latency() == 2'000'000);
}

TEST_CASE("without an endpoint only a single end of speech counts") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{1});
    recorder.mark(turn, Event::vad_started, MonotonicTime{1'000'000});
    recorder.mark(turn, Event::vad_ended, MonotonicTime{2'000'000});
    SUBCASE("a start after the first TX progress keeps it") {
        recorder.mark(turn, Event::tx_progress, MonotonicTime{4'000'000});
        recorder.mark(turn, Event::vad_started, MonotonicTime{4'500'000});
        recorder.mark(turn, Event::vad_ended, MonotonicTime{4'600'000});
        journal.poll(recorder);
        CHECK(journal[0].at_us(Event::vad_ended) == 2'000'000);
    }
    SUBCASE("a second segment may be noise or speech") {
        recorder.mark(turn, Event::vad_started, MonotonicTime{3'500'000});
        recorder.mark(turn, Event::vad_ended, MonotonicTime{3'900'000});
        recorder.mark(turn, Event::tx_progress, MonotonicTime{4'000'000});
        journal.poll(recorder);
        CHECK_FALSE(journal[0].at_us(Event::vad_ended));
        recorder.endpoint(turn, MonotonicTime{3'950'000}); // Now it was speech.
        journal.poll(recorder);
        CHECK(journal[0].at_us(Event::vad_ended) == 3'900'000);
    }
}

TEST_CASE("speech that began after the limit or still goes on has no marks to compare") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    const auto turn = recorder.begin(Origin::button, MonotonicTime{1});
    recorder.mark(turn, Event::vad_started, MonotonicTime{300});
    recorder.mark(turn, Event::vad_ended, MonotonicTime{400});
    recorder.endpoint(turn, MonotonicTime{200});
    const auto open = recorder.begin(Origin::button, MonotonicTime{1000});
    recorder.mark(open, Event::vad_started, MonotonicTime{1100});
    recorder.endpoint(open, MonotonicTime{1200});
    recorder.mark(open, Event::vad_ended, MonotonicTime{1300});
    journal.poll(recorder);
    CHECK_FALSE(journal[0].at_us(Event::vad_started));
    CHECK_FALSE(journal[0].at_us(Event::vad_ended));
    CHECK(journal[1].at_us(Event::vad_started) == 1100);
    CHECK_FALSE(journal[1].at_us(Event::vad_ended));
}

TEST_CASE("the last PCM of an aborted turn is the last one") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{1});
    for (const std::uint64_t at : {20U, 40U, 30U}) {
        recorder.mark(turn, Event::abort_last_old_pcm, MonotonicTime{at});
    }
    journal.poll(recorder);
    CHECK(journal[0].at_us(Event::abort_last_old_pcm) == 40);
}

TEST_CASE("a queue sample without an age is refused") {
    static bool violated;
    violated = false;
    const auto previous = mikrobi::contract::set_handler(
        [](const mikrobi::contract::Violation &) noexcept { violated = true; });
    Slots slots;
    Recorder recorder{&slots};
    recorder.mark(Attempt{1}, Event::queue_sampled, MonotonicTime{5});
    mikrobi::contract::set_handler(previous);
#if !defined(NDEBUG) || defined(MIKROBI_SANITIZED)
    CHECK(violated);
#else
    CHECK_FALSE(violated);
#endif
    Entry entry;
    CHECK_FALSE(recorder.take(entry));
}

TEST_CASE("positions and totals run over 2^32") {
    Slots slots;
    Recorder recorder{&slots, UINT32_MAX - 10};
    Journal journal;
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{1});
    recorder.count(turn, Count::drops, UINT32_MAX);
    const auto before = recorder.total(Count::drops);
    recorder.count(turn, Count::drops, 5);
    CHECK(recorder.total(Count::drops) - before == 5);
    for (std::uint32_t i = 0; i < 10 * slot_count; ++i) {
        recorder.mark(turn, Event::listen_started, MonotonicTime{1000 - i});
        if (i % 32 == 31) {
            journal.poll(recorder);
        }
    }
    CHECK(recorder.lost() == 0);
    CHECK(journal[0].at_us(Event::listen_started) == 1000 - (10 * slot_count - 1));
    CHECK(journal[0].counts[static_cast<std::size_t>(Count::drops)] == UINT32_MAX); // Saturates.
    for (std::uint32_t i = 0; i <= slot_count; ++i) {
        recorder.mark(turn, Event::listen_started, MonotonicTime{1});
    }
    CHECK(recorder.lost() == 1);
}

TEST_CASE("a recorder that is full across 2^32 still counts and goes on") {
    Slots slots;
    Recorder recorder{&slots, UINT32_MAX - 10};
    for (std::uint32_t i = 0; i < slot_count + 3; ++i) {
        recorder.mark(Attempt{1}, Event::listen_started, MonotonicTime{i});
    }
    CHECK(recorder.lost() == 3);
    Entry entry;
    for (std::uint32_t i = 0; i < slot_count; ++i) {
        REQUIRE(recorder.take(entry));
        CHECK(entry.at_us == i);
    }
    CHECK_FALSE(recorder.take(entry));
    recorder.mark(Attempt{1}, Event::listen_started, MonotonicTime{99});
    CHECK(recorder.take(entry));
    CHECK(entry.at_us == 99);
}

TEST_CASE("a full journal keeps the first turns and counts the others") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    for (std::size_t i = 0; i < Journal::capacity + 2; ++i) {
        recorder.finish(recorder.begin(Origin::resume, MonotonicTime{i}), Outcome::ok);
        journal.poll(recorder);
    }
    CHECK(journal.size() == Journal::capacity);
    CHECK(journal[0].at_us(Event::resume_requested) == 0);
    CHECK(journal.turns_lost() == 2);
    CHECK(journal.unmatched() == 4);

    journal.clear();
    CHECK(journal.size() == 0);
    const auto open = recorder.begin(Origin::resume, MonotonicTime{50});
    journal.poll(recorder);
    journal.clear();
    recorder.finish(open, Outcome::empty);
    journal.poll(recorder);
    REQUIRE(journal.size() == 1);
    CHECK(journal[0].at_us(Event::resume_requested) == 50);
    CHECK(journal[0].outcome == Outcome::empty);
}

TEST_CASE("without slots only the totals are kept") {
    Recorder recorder{nullptr};
    recorder.watch(Count::drops);
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{1});
    recorder.count(turn, Count::drops, 3);
    recorder.finish(turn, Outcome::ok);
    Entry entry;
    CHECK_FALSE(recorder.take(entry));
    CHECK(recorder.total(Count::drops) == 3);
    CHECK(recorder.lost() == 0);
}

TEST_CASE("writers on several threads lose nothing uncounted and tear nothing") {
    constexpr std::uint32_t writers = 3;
    constexpr std::uint32_t entries = 20'000;
    const auto slots = std::make_unique<Slots>();
    Recorder recorder{slots.get(), UINT32_MAX - 1000};
    std::atomic<std::uint32_t> running{writers};
    std::vector<std::thread> threads;
    for (std::uint32_t writer = 1; writer <= writers; ++writer) {
        threads.emplace_back([&, writer] {
            for (std::uint32_t i = 1; i <= entries; ++i) {
                recorder.queue_age(Attempt{writer}, i, MonotonicTime{std::uint64_t{i} << 32U | i});
            }
            --running;
        });
    }
    std::uint32_t taken = 0;
    bool whole = true;
    std::array<std::uint32_t, writers + 1> last{};
    const auto drain = [&] {
        Entry entry;
        while (recorder.take(entry)) {
            ++taken;
            auto &previous = last[entry.attempt];
            whole = whole && entry.at_us == (std::uint64_t{entry.value} << 32U | entry.value) &&
                    entry.value > previous;
            previous = entry.value;
        }
    };
    while (running > 0) {
        drain();
    }
    for (auto &thread : threads) {
        thread.join();
    }
    drain();
    CHECK(whole);
    CHECK(taken + recorder.lost() == writers * entries);
}
