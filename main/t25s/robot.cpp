#include "robot.hpp"

#include "audio/esp_i2s.hpp"
#include "board/adc_supply.hpp"
#include "home_network.hpp"
#include "mikrobi/app/build_name.hpp"
#include "mikrobi/net/built_server.hpp"
#include "mikrobi/ports/board_clock.hpp"
#include "mikrobi/ports/robot.hpp"
#include "mikrobi/ports/settings_part.hpp"
#include "nvs_records.hpp"
#include "wake/tflm_engine.hpp"

#include <algorithm>
#include <cinttypes>
#include <memory>
#include <new>
#include <optional>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/semphr.h"

namespace mikrobi::robot {

namespace {
constexpr auto tag = "robot";

// Stacks are in bytes and in internal RAM. All sizes and priorities are first guesses that nobody
// has measured. FW-023 does.
struct Plan {
    const char *name;
    BaseType_t core;
    UBaseType_t priority;
    std::uint32_t stack;
};
// The DMA holds 60 ms at most, so this is above everything on its core but two SDK tasks. `ipc1`
// (24) runs short calls that core 0 makes, for example to set up an interrupt or write flash.
// lwIP (18) would run on either core, so common.defaults pins it to core 0, where Wi-Fi, esp_timer,
// the event loop and the main task are too. The timer service (1) may come, below the front. DSP
// and Opus run in this task too, because one turn is either capture or playback. Opus needs 24 KiB
// (ARCHITECTURE), and the legacy firmware had only 2.5 KiB of that left. The rest is for the calls
// around it.
constexpr Plan audio_plan{"audio", 1, 17, 28 * 1024};
// Wi-Fi, TLS, WebSocket and the turn. Below the tasks of the radio and of lwIP, which feed it. The
// TLS handshake computes in here, and so do the restart of the radio and the use of NVS, which
// needs an internal stack. The compiler's frames give no bound for Mbed TLS.
constexpr Plan session_plan{"session", 0, 7, 16 * 1024};
// The wake phrases, if there are models. Never next to Opus, because the detector gets nothing
// while the robot listens or speaks. The queue covers 160 ms, and a late detector only starts
// afresh.
constexpr Plan wake_plan{"wake", 1, 5, 8 * 1024};
// Button, eyes, light, volume and battery. Everything else may delay a picture.
constexpr Plan front_plan{"front", 1, 2, 6 * 1024};

constexpr TickType_t pass = pdMS_TO_TICKS(2);
static_assert(pass > 0, "the tick is too slow for the eyes and the session");

// In the dark there is only the button, whose edge takes three looks.
constexpr TickType_t rest = pdMS_TO_TICKS(10);
static_assert(power::attenuation(0) <= audio::driver::Es8388::max_attenuation);

template <const Plan &plan> struct Task {
    StackType_t stack[plan.stack];
    StaticTask_t memory;
    StaticSemaphore_t ended_memory;
    SemaphoreHandle_t ended = nullptr;
    TaskHandle_t handle = nullptr;
    std::atomic<bool> stopping{false};

    void start(TaskFunction_t run) noexcept {
        ended = xSemaphoreCreateBinaryStatic(&ended_memory);
        handle = xTaskCreateStaticPinnedToCore(run, plan.name, plan.stack, nullptr, plan.priority,
                                               stack, &memory, plan.core);
    }
    [[noreturn]] void end() noexcept {
        xSemaphoreGive(ended);
        vTaskDelete(nullptr);
        for (;;) { // Not reached.
        }
    }
    bool stop(std::uint32_t limit_ms) noexcept {
        stopping = true;
        return xSemaphoreTake(ended, pdMS_TO_TICKS(limit_ms)) == pdTRUE;
    }
};
Task<audio_plan> audio_task;
Task<session_plan> session_task;
Task<wake_plan> wake_task;
Task<front_plan> front_task;

// The I2S port waits for a notification of the audio task, so a ring is one more of them.
class TaskBells final : public app::Bells {
  public:
    void start() noexcept { answer_ = xSemaphoreCreateBinaryStatic(&memory_); }
    void ring_audio() noexcept override { xTaskNotifyGive(audio_task.handle); }
    void ring_caller() noexcept override { xSemaphoreGive(answer_); }
    void await_audio(std::uint32_t limit_us) noexcept override {
        // The first tick may come at once.
        xSemaphoreTake(answer_, pdMS_TO_TICKS(limit_us / 1000) + 1);
    }

  private:
    StaticSemaphore_t memory_{};
    SemaphoreHandle_t answer_ = nullptr;
};

// Names and numbers only, see app::Event.
class Log final : public app::Observer {
  public:
    void note(const app::Event &event) override {
        ESP_LOGI(tag, "%s %" PRIu32 " %" PRIu32 " %" PRId64, event.name, event.turn, event.stream,
                 event.value);
    }
};

// What more than one task or the interrupt touches is in internal RAM, because of the atomics.
struct Parts {
    Parts(const Board &board, diag::Recorder &marks) noexcept
        : board_(board), recorder(marks), clock(board.driver), bus(board.driver),
          codec(bus, board::selected::audio::i2c_address),
          duplex(i2s, codec, audio::driver::microphone_slot()), remote(bells, clock) {}

    const Board board_;
    diag::Recorder &recorder;
    ports::BoardClock clock;
    board::I2cBus bus;
    audio::driver::EspI2s i2s;
    audio::driver::Es8388 codec;
    audio::driver::Duplex duplex;
    board::AdcSupply supply;
    TaskBells bells;
    app::RemoteVoice remote;
    ports::Shared shared;
    std::optional<wake::Queue> ears; // Its store is in PSRAM.
    // Of one task each, large, and in PSRAM.
    void *audio_place = nullptr;
    void *session_place = nullptr;
    void *engine_place = nullptr;
    void *phrases_place = nullptr;
};
alignas(Parts) std::byte parts_place[sizeof(Parts)];
Parts *parts = nullptr;

// The heap itself only aligns to 4 bytes.
template <typename Part> void *psram_for() noexcept {
    return heap_caps_aligned_alloc(alignof(Part), sizeof(Part), MALLOC_CAP_SPIRAM);
}

void run_audio(void *) {
    auto &robot = *parts;
    auto &audio = *new (robot.audio_place)
                      ports::AudioPart(robot.duplex, robot.clock, robot.remote, robot.shared,
                                       &robot.recorder, robot.ears ? &*robot.ears : nullptr);
    // The start writes it again and checks it. Later changes come from the front.
    robot.codec.attenuate(power::attenuation(robot.shared.volume));
    audio.start(); // The session reports a failure and shows it.
    const auto wait = [&robot] { robot.i2s.wait(10'000); };
    while (!audio_task.stopping) {
        wait();
        audio.poll();
    }
    audio.stop(wait);
    audio_task.end();
}

app::Link::Config link_config(bool usable) {
    app::Link::Config config;
    config.board = board::selected::name;
    char hash[17]{};
    esp_app_get_elf_sha256(hash, sizeof(hash));
    config.build = app::BuildName(esp_app_get_description()->version, hash).c_str();
    if (usable) {
        const std::string_view host = net::built_server->host;
        host.copy(config.endpoint.host.data(), config.endpoint.host.size() - 1);
        config.endpoint.port = net::built_server->port;
        config.bearer = net::built_server->bearer;
    }
    return config;
}

bool fill_random(std::uint8_t *out, std::size_t size) {
    esp_fill_random(out, size); // The radio is on whenever somebody asks.
    return true;
}

wss::Slot slot(host::BufferPool &pool, std::uint16_t index) {
    const auto buffer = pool.buffer(index);
    return {buffer, pool.core_data(buffer.handle)};
}

void run_session(void *) {
    auto &robot = *parts;
    // Until then the radio is off. A failed codec is no reason to stay offline, because somebody
    // has to be able to look at the robot.
    const auto began = robot.clock.now();
    while (!ports::radio_may_start(robot.shared, began, robot.clock.now())) {
        if (session_task.stopping) {
            session_task.end(); // Nothing to say goodbye to.
        }
        vTaskDelay(pass);
    }
    static host::BufferPool pool{2, 2, wss::send_capacity};
    static net::HomeNetwork home{robot.clock, pool, net::built_server};
    static Log log;
    const auto setup = home.start();
    const bool usable = setup == net::Setup::ok && net::built_server->bearer != nullptr;
    if (!usable) { // A person has to help. The face shows an error and nothing ever connects.
        ESP_LOGE(tag, "no connection: setup %u, bearer %s", static_cast<unsigned>(setup),
                 net::built_server != nullptr && net::built_server->bearer != nullptr ? "present"
                                                                                      : "missing");
    }
    auto &talk = *new (robot.session_place)
                     ports::Conversation({home.port(), robot.clock, robot.remote, log,
                                          slot(pool, 0), slot(pool, 1), &robot.recorder},
                                         link_config(usable), fill_random, robot.shared);
    static net::NvsRecords records; // After `start`, which reads the networks from the same store.
    static ports::SettingsPart settings{records, robot.clock, robot.shared, net::keep_settings};
    if constexpr (!net::keep_settings) {
        ESP_LOGW(tag, "settings are not kept, the volume starts at %u %%",
                 static_cast<unsigned>(ports::Shared::first_volume));
    }
    const auto poll = [&] {
        home.poll();
        settings.poll();
        talk.poll(home.ready(), home.wifi().online() != 0);
        if (talk.doubts_time()) {
            home.doubt_time();
        }
        vTaskDelay(pass);
    };
    while (!session_task.stopping) {
        poll();
    }
    talk.stop();
    while (!talk.stopped()) {
        poll();
    }
    home.stop();
    const auto limit = robot.clock.now().us + 1'000'000; // A dead radio never says that it is off.
    while (!home.off() && robot.clock.now().us < limit) {
        home.poll();
        vTaskDelay(pass);
    }
    session_task.end();
}

unsigned thousandths(float value) noexcept { return static_cast<unsigned>(value * 1000); }

// Numbers only, for the owner who tunes the cutoffs.
void log_wake(ports::WakePart &phrases, unsigned models) noexcept {
    for (unsigned model = 0; model < models; ++model) {
        const auto stats = phrases.detector().take_stats(model);
        ESP_LOGI(
            tag,
            "wake model %u: %" PRIu32 " runs, %" PRIu32 " failed, average %" PRIu32
            " us, longest %" PRIu32 " us, best score 0.%03u",
            model, stats.runs, stats.failures,
            static_cast<std::uint32_t>(stats.total_us / std::max<std::uint32_t>(stats.runs, 1)),
            stats.max_us, std::min(thousandths(stats.peak), 999U));
    }
    ESP_LOGI(tag, "wake: %" PRIu32 " blocks dropped, %" PRIu32 " fresh starts, %u B of stack left",
             parts->ears->dropped(), phrases.detector().restarts(),
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
}

void run_wake(void *) {
    auto &robot = *parts;
    auto &engine = *new (robot.engine_place) wake::TflmEngine;
    if (!engine.start(wake::table)) {
        ESP_LOGE(tag, "the wake models do not start, only the button works");
        wake_task.end(); // The queue stays full, which costs the audio task a count.
    }
    wake::Rules rules{};
    for (unsigned model = 0; model < wake::table.count; ++model) {
        rules[model] = wake::table.models[model].rule;
        ESP_LOGI(tag, "wake model %u uses %u B of its arena", model,
                 static_cast<unsigned>(engine.arena_used(model)));
    }
    auto &phrases = *new (robot.phrases_place)
                        ports::WakePart(engine, rules, *robot.ears, robot.clock, robot.shared);
    constexpr std::uint64_t minute_us = 60'000'000;
    auto next = robot.clock.now().us + minute_us;
    while (!wake_task.stopping) {
        if (const auto hit = phrases.poll()) {
            ESP_LOGI(tag, "wake heard: model %u, score 0.%03u", static_cast<unsigned>(hit->model),
                     std::min(thousandths(hit->score), 999U));
        }
        if (robot.clock.now().us >= next) {
            next += minute_us;
            log_wake(phrases, wake::table.count);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    wake_task.end();
}

// False without models or without memory. Then the robot works with the button only.
bool prepare_wake() noexcept {
    if (wake::table.count == 0) {
        ESP_LOGW(tag, "no wake model in this image, only the button works");
        return false;
    }
    void *const store = psram_for<wake::Queue::Store>();
    parts->engine_place = psram_for<wake::TflmEngine>();
    parts->phrases_place = psram_for<ports::WakePart>();
    if (store == nullptr || parts->engine_place == nullptr || parts->phrases_place == nullptr) {
        heap_caps_free(store);
        heap_caps_free(parts->engine_place);
        heap_caps_free(parts->phrases_place);
        ESP_LOGE(tag, "no memory for the wake models, only the button works");
        return false;
    }
    parts->ears.emplace(*new (store) wake::Queue::Store);
    return true;
}

// For the owner who compares it with a meter: about each 5 % and each change of the cable.
void log_battery(const power::Charge &now, std::optional<power::Charge> &logged) noexcept {
    if (logged && logged->external == now.external && logged->low == now.low &&
        std::max(logged->percent, now.percent) - std::min(logged->percent, now.percent) < 5) {
        return;
    }
    logged = now;
    ESP_LOGI(tag, "battery %u %%, %u mV, %s%s, %u B of the front's stack left",
             static_cast<unsigned>(now.percent), static_cast<unsigned>(now.millivolts),
             now.external ? "external power" : "on battery", now.low ? ", low" : "",
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
}

void run_front(void *) {
    auto &robot = *parts;
    if (!robot.supply.start()) {
        ESP_LOGE(tag, "no battery measurement");
    }
    static ports::FrontPart front{
        {robot.board_.bring_up, robot.board_.panel, robot.codec, robot.supply},
        robot.clock,
        robot.board_.strips,
        esp_random(),
        robot.shared};
    std::optional<power::Charge> logged;
    bool codec_known = false;
    while (!front_task.stopping) {
        front.poll();
        if (front.codec_known() && !codec_known) { // Without this line a reset goes unnoticed.
            codec_known = true;
            ESP_LOGI(tag, "the registers of the codec read back");
        }
        if (front.charge()) {
            log_battery(*front.charge(), logged);
        }
        vTaskDelay(front.resting() ? rest : pass);
    }
    while (!front.close()) {
        vTaskDelay(pass);
    }
    front_task.end();
}

} // namespace

bool start(const Board &board, diag::Recorder &recorder) noexcept {
    MIKROBI_REQUIRE(parts == nullptr);
    void *const audio = psram_for<ports::AudioPart>();
    void *const session = psram_for<ports::Conversation>();
    if (audio == nullptr || session == nullptr) {
        heap_caps_free(audio);
        heap_caps_free(session);
        return false;
    }
    parts = new (parts_place) Parts(board, recorder);
    parts->audio_place = audio;
    parts->session_place = session;
    parts->bells.start();
    const bool listens = prepare_wake();
    audio_task.start(run_audio); // First, because the session rings it.
    if (listens) {
        wake_task.start(run_wake);
    }
    front_task.start(run_front);
    session_task.start(run_session);
    return true;
}

ports::Vitals vitals() noexcept {
    MIKROBI_REQUIRE(parts != nullptr);
    return ports::vitals(parts->shared, parts->remote, parts->clock.now());
}

bool stop() noexcept {
    MIKROBI_REQUIRE(parts != nullptr);
    // The session last speaks through the audio task, so that one follows it.
    const bool session = session_task.stop(6000);
    const bool audio = audio_task.stop(4000);
    const bool wake = !parts->ears || wake_task.stop(1000);
    const bool front = front_task.stop(1000);
    return session && audio && wake && front;
}

} // namespace mikrobi::robot
