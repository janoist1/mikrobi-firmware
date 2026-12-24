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
    void finish() noexcept {
        now.volume = asked;
        ended = job;
    }
    tools::State now{50, {}, false};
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
