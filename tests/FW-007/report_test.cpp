#include <doctest.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>

#include "mikrobi/diagnostics/report.hpp"

using namespace mikrobi::diag;
using mikrobi::hal::MonotonicTime;

namespace {

struct Printed {
    std::string text;
    std::size_t largest{};
    Output output{this, [](void *self, std::string_view piece) noexcept {
                      auto &printed = *static_cast<Printed *>(self);
                      printed.text += piece;
                      printed.largest = std::max(printed.largest, piece.size());
                  }};
};

void poll(Recorder &recorder, Journal &journal) { journal.poll(recorder); }

// A boot, a spoken turn and its automatic resume that the user ended.
void conversation(Recorder &recorder, Journal &journal) {
    // Nobody watches the others, so they are null and no evidence.
    recorder.watch(Count::underruns);
    recorder.watch(Count::clipped_prefixes);
    const auto boot = recorder.begin(Origin::boot, MonotonicTime{0});
    recorder.mark(boot, Event::app_entry, MonotonicTime{310'000});
    recorder.mark(boot, Event::wake_ready, MonotonicTime{1'900'000});
    recorder.finish(boot, Outcome::ok);

    const std::uint64_t t = 5'000'000'000; // Past 2^32 microseconds.
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{t});
    recorder.mark(turn, Event::preroll_start, MonotonicTime{t - 500'000});
    recorder.mark(turn, Event::listen_started, MonotonicTime{t + 8'000});
    recorder.mark(turn, Event::first_uplink_write, MonotonicTime{t + 60'999});
    recorder.mark(turn, Event::vad_started, MonotonicTime{t + 200'000});
    recorder.mark(turn, Event::vad_ended, MonotonicTime{t + 1'400'000});
    recorder.endpoint(turn, MonotonicTime{t + 2'000'000});
    recorder.mark(turn, Event::vad_started, MonotonicTime{t + 2'100'000}); // Noise.
    recorder.mark(turn, Event::vad_ended, MonotonicTime{t + 2'300'000});
    recorder.mark(turn, Event::first_downlink_accepted, MonotonicTime{t + 2'500'000});
    recorder.mark(turn, Event::first_pcm_submitted, MonotonicTime{t + 2'540'000});
    recorder.mark(turn, Event::tx_progress, MonotonicTime{t + 2'550'000});
    recorder.queue_age(turn, 21'000, MonotonicTime{t + 70'000});
    recorder.count(turn, Count::underruns, 2);
    recorder.finish(turn, Outcome::ok);
    poll(recorder, journal);

    const auto resumed = recorder.begin(Origin::resume, MonotonicTime{t + 9'000'000});
    recorder.mark(resumed, Event::listen_started, MonotonicTime{t + 9'005'000});
    recorder.mark(resumed, Event::first_uplink_write, MonotonicTime{t + 9'098'000});
    recorder.mark(resumed, Event::abort_received, MonotonicTime{t + 9'500'000});
    recorder.mark(resumed, Event::abort_output_dropped, MonotonicTime{t + 9'520'000});
    recorder.finish(resumed, Outcome::cancelled);
    poll(recorder, journal);
}

// Only this turn is left after the others were reported, because a loss concerns them all.
void crowded_turn(Recorder &recorder, Journal &journal) {
    const std::uint64_t t = 5'000'000'000;
    journal.clear();
    const auto crowded = recorder.begin(Origin::button, MonotonicTime{t + 20'000'000});
    for (std::uint32_t i = 0; i < slot_count; ++i) {
        recorder.mark(crowded, Event::listen_started, MonotonicTime{t + 20'010'000});
    }
    poll(recorder, journal);
}

} // namespace

// tests/quality/test_diagnostics.py reads the same file with the FW-002 parser and the registry.
TEST_CASE("the report of a run is the text that the parser is tested with") {
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    conversation(recorder, journal);
    Printed printed;
    report(printed.output, journal, recorder.lost());
    crowded_turn(recorder, journal);
    report(printed.output, journal, recorder.lost());
    report(printed.output, recorder);
    // The limits of the bench: 95 KiB free when idle, 40 KiB under load, 32 KiB largest DMA block.
    report(printed.output, Heap{{97'280, 61'440, 53'248}, {90'112, 57'344, 32'768}, {7, 5, 6}});
    report_window(printed.output,
                  Heap{{81'920, 40'960, 45'056}, {73'728, 36'864, 32'768}, {7, 5, 6}});
    // The idle counter of core 0 wraps, and so does the printed clock in another run.
    report(printed.output, Cpu{1'000'000'000'500, {4'294'867'296, 10}});
    report(printed.output, Cpu{1'000'001'000'500, {150'000, 600'010}});
    const Task tasks[]{{3, 1, 2'048}, {7, 18, 620}, {9, 5, 1'100}};
    report(printed.output, tasks, 3);

    std::ifstream file{REPORT_FILE};
    std::stringstream expected;
    expected << file.rdbuf();
    CHECK(printed.text == expected.str());
    CHECK(printed.largest <= 128);
}

TEST_CASE("the largest numbers and an empty run stay well formed") {
    Printed printed;
    report(printed.output, Journal{}, UINT32_MAX);
    report(printed.output, nullptr, 0);
    report(printed.output, Cpu{UINT64_MAX, {UINT32_MAX, 0}});
    CHECK(printed.text == "diagnostics: events_lost 4294967295 turns_lost 0 unmatched 0\n"
                          "stack:\n{\"counters\":{\"stack_minimum_headroom_bytes\":null}}\n"
                          "cpu: wall_us 73709551615, idle0_us 4294967295, idle1_us 0\n");
}

TEST_CASE("a mark before the origin or beyond seven days is not a number") {
    constexpr std::uint64_t week = 604'800'000'000;
    Slots slots;
    Recorder recorder{&slots};
    Journal journal;
    const auto turn = recorder.begin(Origin::wake, MonotonicTime{10});
    recorder.mark(turn, Event::listen_started, MonotonicTime{9});
    recorder.mark(turn, Event::first_uplink_write, MonotonicTime{9 + week});
    recorder.mark(turn, Event::first_pcm_submitted, MonotonicTime{11 + week});
    journal.poll(recorder);
    Printed printed;
    report(printed.output, journal, 0);
    CHECK(printed.text.find("wake=0 button=- resume=- open=- opened=- listen=- up1=604799999 "
                            "tts_start=- down1=- pcm1=- tts_stop=-\n") != std::string::npos);
    CHECK(printed.text.find("\"device_listen_started\":1,") != std::string::npos);
    CHECK(printed.text.find("\"device_first_uplink_write\":604800000001,") != std::string::npos);
    CHECK(printed.text.find("\"device_first_pcm_submitted\":null,") != std::string::npos);
}
