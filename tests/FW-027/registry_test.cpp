#include <doctest.h>

#include <string>
#include <vector>

#include "mikrobi/tools/registry.hpp"

using namespace mikrobi;

namespace {
constexpr std::uint64_t ms = 1000;

// A worker that ends its job when the test says so.
struct Worker final : tools::Device {
    tools::State state() const noexcept override { return now; }
    void set_volume(std::uint8_t percent, std::uint32_t number) noexcept override {
        asked = percent;
        job = number;
        ++starts;
        if (quick) {
            finish();
        }
    }
    std::uint32_t done() const noexcept override { return ended; }
    tools::Tuning &tuning() noexcept override { return hearing; }
    bool talking() const noexcept override { return talks; }
    void finish() noexcept {
        now.volume = asked;
        ended = job;
    }
    tools::State now{50, {}, false};
    tools::Tuning hearing{{300, 200, 300, 853, 0, 0, 0, 0}};
    bool talks = false;
    std::uint8_t asked = 0;
    std::uint32_t job = 0, ended = 0;
    int starts = 0;
    bool quick = true;
};

struct Desk {
    void call(const std::string &id, const std::string &name, const std::string &args,
              std::uint32_t ttl = 100, std::uint64_t late_us = 0) {
        registry.call({id, name, {args}, ttl}, now, now + late_us);
    }
    void volume(const std::string &id, int level, std::uint32_t ttl = 100) {
        call(id, "volume", "{\"level\":" + std::to_string(level) + "}", ttl);
    }
    // Everything that would go to the server.
    std::vector<std::string> said() {
        std::vector<std::string> out;
        registry.poll(now);
        while (const auto *result = registry.front()) {
            out.push_back(std::string(result->id) + " " + std::string(result->status) +
                          (result->data ? " " + std::string(result->data->json) : ""));
            registry.pop();
        }
        return out;
    }
    Worker worker;
    tools::Registry registry{worker};
    std::uint64_t now = 1'000'000;
};
using Said = std::vector<std::string>;
} // namespace

TEST_CASE("status tells the volume, and the battery only if it is measured") {
    Desk desk;
    desk.call("a", "status", "{}");
    CHECK(desk.said() == Said{R"(a ok {"level":50})"});
    desk.worker.now = {100, 7, false};
    desk.call("a", "status", " { } "); // A read runs again under any ID.
    CHECK(desk.said() == Said{R"(a ok {"level":100,"battery":7,"charging":false})"});
    desk.worker.now = {10, 100, true};
    desk.call("b", "status", "{}");
    CHECK(desk.said() == Said{R"(b ok {"level":10,"battery":100,"charging":true})"});
    CHECK(desk.worker.starts == 0);
}

TEST_CASE("the same call runs once, and another body under its ID is refused") {
    Desk desk;
    desk.volume("a", 70);
    CHECK(desk.said() == Said{R"(a ok {"level":70})"});
    desk.worker.now.volume = 30; // By the button. The outcome is still that of the call.
    desk.call("a", "volume", "{ \"level\" : 70 }");
    CHECK(desk.said() == Said{R"(a ok {"level":70})"});
    desk.volume("a", 80);
    desk.volume("a", 70, 101);
    CHECK(desk.said() == Said{"a invalid", "a invalid"});
    CHECK(desk.worker.starts == 1);
}

TEST_CASE("wrong arguments and unknown methods touch nothing") {
    Desk desk;
    for (const std::string args :
         {"{}", R"({"level":101})", R"({"level":4294967396})", R"({"level":-0})",
          R"({"level":1.0})", R"({"level":1e1})", R"({"level":"1"})", R"({"level":true})",
          R"({"level":1,"x":2})", R"({"x":1})", R"({"\u006cevel":1})"}) {
        CAPTURE(args);
        desk.call("a", "volume", args);
        CHECK(desk.said() == Said{"a invalid"});
    }
    desk.call("a", "status", R"({"level":1})");
    CHECK(desk.said() == Said{"a invalid"});
    desk.call("a", "camera.capture", "{}");
    CHECK(desk.said() == Said{"a denied"});
    CHECK(desk.worker.starts == 0);
    desk.volume("a", 0); // A refusal has not used up the ID.
    CHECK(desk.said() == Said{R"(a ok {"level":0})"});
}

TEST_CASE("a job has until its deadline and not a microsecond longer") {
    Desk desk;
    desk.worker.quick = false;
    desk.volume("a", 70);
    CHECK(desk.said().empty());
    desk.now += 100 * ms - 1;
    SUBCASE("in time") {
        desk.worker.finish();
        CHECK(desk.said() == Said{R"(a ok {"level":70})"});
    }
    SUBCASE("late") {
        CHECK(desk.said().empty());
        desk.now += 1;
        desk.worker.finish();
        CHECK(desk.said() == Said{"a unknown"});
        CHECK(desk.said().empty());
        desk.volume("a", 70);
        CHECK(desk.said() == Said{"a unknown"});
        CHECK(desk.worker.starts == 1);
    }
}

TEST_CASE("a call that was read after its deadline does not begin") {
    Desk desk;
    desk.call("a", "volume", R"({"level":70})", 100, 100 * ms);
    CHECK(desk.said() == Said{"a failed"});
    desk.volume("a", 70);
    CHECK(desk.said() == Said{"a failed"});
    CHECK(desk.worker.starts == 0);
}

TEST_CASE("a stuck job delays no read, refuses a second one and is over at its deadline") {
    Desk desk;
    desk.worker.quick = false;
    desk.volume("a", 70);
    desk.call("b", "status", "{}");
    desk.volume("c", 80);
    desk.volume("a", 70);
    CHECK(desk.said() == Said{R"(b ok {"level":50})", "c busy", "a pending"});
    desk.now += 100 * ms;
    desk.volume("c", 80); // Not stored before, so it may run now.
    CHECK(desk.said() == Said{"a unknown"});
    desk.worker.ended = desk.worker.job - 1; // The stuck one ends after all.
    CHECK(desk.said().empty());
    desk.worker.finish();
    CHECK(desk.said() == Said{R"(c ok {"level":80})"});
}

TEST_CASE("a new session gets no result of the old one, but may ask for it") {
    Desk desk;
    desk.worker.quick = false;
    desk.call("s", "status", "{}");
    desk.volume("a", 70);
    desk.registry.close();
    CHECK(desk.said().empty());
    SUBCASE("while it runs") {
        desk.volume("a", 70);
        desk.worker.finish();
        CHECK(desk.said() == Said{"a pending", R"(a ok {"level":70})"});
    }
    SUBCASE("afterwards") {
        desk.worker.finish();
        CHECK(desk.said().empty());
        desk.volume("a", 70);
        CHECK(desk.said() == Said{R"(a ok {"level":70})"});
    }
    CHECK(desk.worker.starts == 1);
}

TEST_CASE("results that nobody takes and a full ledger are bounded") {
    Desk desk;
    SUBCASE("results") {
        for (int i = 0; i < 9; ++i) {
            desk.volume("a" + std::to_string(i), 20 + i);
        }
        CHECK(desk.worker.starts == 4); // What cannot be answered is not done.
        CHECK(desk.said().size() == tools::Registry::waiting);
        desk.worker.quick = false;
        desk.volume("b", 60);
        for (int i = 0; i < 9; ++i) {
            desk.call("s", "status", "{}");
        }
        desk.worker.finish();
        const auto said = desk.said();
        REQUIRE(said.size() == tools::Registry::waiting);
        CHECK(said.back() == R"(b ok {"level":60})");
    }
    SUBCASE("ledger") {
        for (int i = 0; i < 64; ++i) {
            desk.volume(std::string(62, 'x') + std::to_string(10 + i), 20);
            desk.said();
        }
        CHECK(desk.worker.starts == 64);
        desk.volume("more", 20);
        CHECK(desk.said() == Said{"more busy"});
        desk.now += tools::Registry::retention_us;
        desk.volume("more", 20);
        CHECK(desk.said() == Said{R"(more ok {"level":20})"});
    }
}

namespace {
// What the robot tells after a change, `{` left out.
std::string set(Desk &desk, const std::string &id, const std::string &rest,
                std::uint32_t ttl = 100) {
    const auto revision = std::to_string(desk.worker.hearing.revision());
    desk.call(id, "audio.set", "{\"revision\":" + revision + "," + rest + "}", ttl);
    return revision;
}
// As the owners of the parts do at a safe moment.
void take(tools::Tuning &hearing) {
    for (std::size_t i = 0; i < tools::knobs; ++i) {
        const auto knob = static_cast<tools::Knob>(i);
        hearing.took(knob, hearing.wanted(knob));
    }
}
std::string ok(const Desk &desk, const std::string &id, const std::string &rest) {
    return id + " ok {\"revision\":" + std::to_string(desk.worker.hearing.revision()) + "," + rest +
           "}";
}
constexpr auto gain_600 = R"("name":"speech_gain","value":600)";
} // namespace

TEST_CASE("the hearing is told with its limits, and without what the robot does not have") {
    Desk desk;
    desk.call("a", "audio.get", "{}");
    CHECK(
        desk.said() ==
        Said{ok(
            desk, "a",
            R"("values":[{"name":"speech_gain","unit":"percent","value":300,"wanted":300,"default":300,"min":100,"max":1600,"step":50},)"
            R"({"name":"hold","unit":"ms","value":200,"wanted":200,"default":200,"min":100,"max":1000,"step":50},)"
            R"({"name":"wake_gain","unit":"percent","value":300,"wanted":300,"default":300,"min":100,"max":1600,"step":100},)"
            R"({"name":"wake_a","unit":"permille","value":853,"wanted":853,"default":853,"min":500,"max":990,"step":5}])")});
    desk.call("a", "audio.get", R"({"revision":1})");
    CHECK(desk.said() == Said{"a invalid"});
}

TEST_CASE("the longest answer about the hearing fits") {
    Desk desk;
    for (std::size_t i = 0; i < tools::knobs; ++i) {
        desk.worker.hearing.offer(static_cast<tools::Knob>(i), 65535);
    }
    desk.call(std::string(64, 'x'), "audio.get", "{}");
    const auto said = desk.said();
    REQUIRE(said.size() == 1);
    CHECK(said[0].size() < 64 + 4 + 1024);
    CHECK(said[0].find("colors") != std::string::npos);
    CHECK(said[0].substr(said[0].size() - 3) == "}]}");
}

TEST_CASE("a new hearing is confirmed when it is in force, and runs once") {
    Desk desk;
    const auto seen = set(desk, "a", gain_600);
    CHECK(desk.said().empty()); // Wanted, but nobody has taken it.
    CHECK(desk.worker.hearing.applied(tools::Knob::speech_gain) == 300);
    desk.volume("b", 70);
    CHECK(desk.said() == Said{"b busy"});
    take(desk.worker.hearing);
    const auto first = ok(desk, "a", R"("waits":false,"value":600)");
    CHECK(desk.said() == Said{first});
    CHECK(seen != std::to_string(desk.worker.hearing.revision()));

    // The outcome of before, whatever holds by now and in whatever order it is written.
    desk.call("a", "audio.set", R"({"value":600,"name":"speech_gain", "revision":)" + seen + "}");
    CHECK(desk.said() == Said{first});
    desk.call("a", "audio.set", R"({"revision":)" + seen + R"(,"name":"hold","value":600})");
    CHECK(desk.said() == Said{"a invalid"});
    desk.call("a", "volume", R"({"level":60})");
    CHECK(desk.said() == Said{"a invalid"});

    set(desk, "c", R"("name":"hold","value":500)");
    take(desk.worker.hearing);
    desk.said();
    set(desk, "d", R"("factory":true)");
    CHECK(desk.said().empty());
    take(desk.worker.hearing);
    CHECK(desk.said() == Said{ok(desk, "d", R"("waits":false)")});
    CHECK(std::to_string(desk.worker.hearing.revision()) == seen); // The same values as before.
}

TEST_CASE("the ends of a range are allowed and nothing beyond them or between two steps") {
    Desk desk;
    desk.worker.talks = true; // Each one is over at once.
    int id = 0;
    const auto allowed = [&](const std::string &name, const std::string &value) {
        set(desk, "a" + std::to_string(++id), R"("name":")" + name + R"(","value":)" + value);
        const auto said = desk.said();
        REQUIRE(said.size() == 1);
        return said[0].find(" ok ") != std::string::npos;
    };
    for (const std::string value : {"100", "1600", "150", "300"}) {
        CAPTURE(value);
        CHECK(allowed("speech_gain", value));
    }
    for (const std::string value : {"50", "1650", "301", "0", "65836", "4294967296", "-100", "1e2",
                                    "300.0", "\"300\"", "true", "null"}) {
        CAPTURE(value);
        CHECK_FALSE(allowed("speech_gain", value));
    }
    CHECK(allowed("hold", "1000"));
    CHECK_FALSE(allowed("hold", "50"));
    CHECK_FALSE(allowed("wake_gain", "150")); // The models take whole multiples.
    CHECK(allowed("wake_a", "990"));
    CHECK(allowed("wake_a", "853")); // Between two steps, but it is the value of the image.
    CHECK_FALSE(allowed("wake_a", "852"));
    for (const std::string name : {"wake_b", "noise_suppression", "", "speech_gai"}) {
        CAPTURE(name);
        CHECK_FALSE(allowed(name, "600"));
    }
}

TEST_CASE("factory values leave a value alone whose owner has not come yet") {
    tools::Tuning tuning{{300, 200, 0, 0, 0}};
    tuning.want(tools::Knob::hold, 400);
    tuning.want(tools::Knob::wake_a, 853); // As the owner does it, just before it is complete.
    tuning.want_factory();
    CHECK(tuning.wanted(tools::Knob::hold) == 200);
    CHECK(tuning.wanted(tools::Knob::wake_a) == 853);
}

TEST_CASE("a hearing with wrong members or of a page that is too old changes nothing") {
    Desk desk;
    const auto now = std::to_string(desk.worker.hearing.revision());
    for (const std::string &args :
         {std::string("{}"), R"({"revision":)" + now + "}", "{" + std::string(gain_600) + "}",
          R"({"revision":)" + now + R"(,"factory":false})",
          R"({"revision":)" + now + R"(,"factory":true,"value":600})",
          R"({"revision":)" + now + R"(,"factory":true,"factory":true})",
          R"({"revision":)" + now + R"(,"level":50,)" + gain_600 + "}",
          R"({"revision":)" + now + R"(,"x":1,)" + gain_600 + "}",
          R"({"revision":)" + now + "," + gain_600 + R"(,"value":600})",
          R"({"revision":)" + now + R"(,"name":5,"value":600})",
          R"({"revision":1,)" + std::string(gain_600) + "}"}) {
        CAPTURE(args);
        desk.call("a", "audio.set", args);
        CHECK(desk.said() == Said{"a invalid"});
    }
    CHECK(std::to_string(desk.worker.hearing.revision()) == now);
    CHECK(desk.worker.starts == 0);
}

TEST_CASE("during a turn a new hearing waits, and its answer has the value in force") {
    Desk desk;
    desk.worker.talks = true;
    set(desk, "a", gain_600);
    CHECK(desk.said() == Said{ok(desk, "a", R"("waits":true,"value":300)")});
    desk.volume("b", 70); // Nobody has to wait for the end of a tale.
    CHECK(desk.said() == Said{R"(b ok {"level":70})"});
    desk.call("c", "audio.get", "{}");
    CHECK(desk.said()[0].find(R"("value":300,"wanted":600)") != std::string::npos);
}

TEST_CASE("a hearing that nobody takes has an open end, and another session may ask for it") {
    Desk desk;
    const auto seen = set(desk, "a", gain_600);
    desk.registry.close();
    desk.now += 100 * ms;
    CHECK(desk.said().empty());
    desk.call("a", "audio.set", R"({"revision":)" + seen + "," + gain_600 + "}");
    CHECK(desk.said() == Said{"a unknown"});
    desk.volume("b", 70);
    CHECK(desk.said() == Said{R"(b ok {"level":70})"});
}

TEST_CASE("a look is a choice of two, and it is in force at once even during a turn") {
    Desk desk;
    desk.worker.hearing.offer(tools::Knob::eyes, 1);
    desk.worker.hearing.offer(tools::Knob::mouth, 2);
    desk.worker.hearing.offer(tools::Knob::colors, 2);
    desk.call("a", "audio.get", "{}");
    CHECK(
        desk.said()[0].find(
            R"({"name":"eyes","unit":"style","value":1,"wanted":1,"default":1,"min":1,"max":2,"step":1},)"
            R"({"name":"mouth","unit":"style","value":2,"wanted":2,"default":2,"min":1,"max":2,"step":1},)"
            R"({"name":"colors","unit":"style","value":2,"wanted":2,"default":2,"min":1,"max":2,"step":1}])") !=
        std::string::npos);
    int id = 0;
    for (const std::string name : {"eyes", "mouth", "colors"}) {
        for (const std::string value : {"0", "3", "257", "65537", "\"classic\""}) {
            CAPTURE(value);
            const auto call = "x" + std::to_string(++id);
            set(desk, call, R"("name":")" + name + R"(","value":)" + value);
            CHECK(desk.said() == Said{call + " invalid"});
        }
    }
    desk.worker.talks = true;
    set(desk, "b", R"("name":"eyes","value":2)");
    CHECK(desk.said().empty()); // The front takes it with its next step.
    take(desk.worker.hearing);
    CHECK(desk.said() == Said{ok(desk, "b", R"("waits":false,"value":2)")});

    // A hearing that waits for the end of the turn holds up no look.
    set(desk, "c", gain_600);
    CHECK(desk.said() == Said{ok(desk, "c", R"("waits":true,"value":300)")});
    set(desk, "d", R"("name":"mouth","value":1)");
    desk.worker.hearing.took(tools::Knob::mouth, 1);
    CHECK(desk.said() == Said{ok(desk, "d", R"("waits":false,"value":1)")});
}
