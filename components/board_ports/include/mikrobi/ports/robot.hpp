#ifndef MIKROBI_PORTS_ROBOT_HPP
#define MIKROBI_PORTS_ROBOT_HPP

#include <array>
#include <atomic>
#include <optional>

#include "mikrobi/app/eyes_face.hpp"
#include "mikrobi/app/mood.hpp"
#include "mikrobi/app/remote_voice.hpp"
#include "mikrobi/app/voice_path.hpp"
#include "mikrobi/cues/explicit.hpp"
#include "mikrobi/ports/board_audio.hpp"
#include "mikrobi/ports/button_port.hpp"
#include "mikrobi/ports/panel_display.hpp"
#include "mikrobi/power/battery.hpp"
#include "mikrobi/power/screen.hpp"
#include "mikrobi/power/volume.hpp"
#include "mikrobi/store/store.hpp"
#include "mikrobi/tools/registry.hpp"
#include "mikrobi/tools/tuning.hpp"
#include "mikrobi/wake/detector.hpp"
#include "mikrobi/wake/queue.hpp"

// The robot in four parts, one for each task: the session, the audio, the wake phrases and what a
// person sees and presses. Each part has one owner. They share nothing but RemoteVoice, wake::Queue
// and Shared.
namespace mikrobi::ports {

// What the parts tell each other. In internal RAM, because it is atomic.
struct Shared {
    std::atomic<app::Expression> expression{app::Expression::sleeping};
    std::atomic<cues::Notice> notice{cues::Notice::none};
    // Of what the speaker plays now, from the audio task for the mouth. See audio::loudness.
    std::atomic<std::uint8_t> loudness{0};
    std::atomic<std::uint32_t> presses{0};    // Taps since the start.
    std::atomic<std::uint32_t> pressed_ms{0}; // When the latest one went down. It may wrap.
    std::atomic<std::uint32_t> heard{0};      // Wake phrases since the start, also refused ones.
    static constexpr std::uint8_t first_volume{store::Settings{}.volume_percent};
    std::atomic<std::uint8_t> volume{first_volume}; // In percent, as somebody wants it.
    // The volume that the codec has taken, from the front. The start of the audio writes the first
    // one, and without that start nothing sounds.
    std::atomic<std::uint8_t> applied{first_volume};
    // A volume that somebody asked for by voice: its job, and the percent in the lowest byte. The
    // front takes it, and says which job the codec has.
    std::atomic<std::uint32_t> asked{0};
    std::atomic<std::uint32_t> obeyed{0};
    // How well the robot hears. The audio task takes the speech gain and the hold, the wake task
    // the rest, both only while nobody talks. That task also brings the values of its models. The
    // front takes the look of the face at any time.
    static constexpr ui::Style first_style{};
    static constexpr tools::Values first_tuning{300,
                                                200,
                                                0,
                                                0,
                                                0,
                                                app::number(first_style.eyes),
                                                app::number(first_style.mouth),
                                                app::number(first_style.colors)};
    tools::Tuning tuning{first_tuning};
    // The battery in percent, plus `external` with the cable, or `unmeasured`.
    static constexpr std::uint8_t external = 128;
    static constexpr std::uint8_t unmeasured = 255;
    std::atomic<std::uint8_t> battery{unmeasured};
    // The latest wake that the session has not taken: twice the block that ended it, plus the
    // model. Zero for none. 32 bits, because the chip has no larger atomics. The block may wrap.
    std::atomic<std::uint32_t> wake{0};
    enum class Sound : std::uint8_t { off, running, failed };
    std::atomic<Sound> sound{Sound::off};
    // Where the start failed, `done` for a transfer that stopped later, or `codec_lost`. Written
    // before `failed`.
    std::atomic<audio::driver::Step> fault{};
    std::atomic<std::uint32_t> faults{0}; // Failed starts, stopped transfers and lost codecs.
    // Good starts of the audio, written before `running`, and the one whose codec the front has
    // found dead. Only the audio task acts on it, because the codec is its own.
    std::atomic<std::uint32_t> starts{0};
    std::atomic<std::uint32_t> lost{0};
    // The lost codec answers with wrong values, so it was reset. Written before `lost`.
    std::atomic<bool> reset{false};
    // Restarts have not cured the wrong values, so nobody judges by them until the next boot.
    std::atomic<bool> doubted{false};
    // When the audio task last found the driver well. Wraps. The driver fails if either direction
    // stands still for 60 ms, and the microphone is always read.
    std::atomic<std::uint32_t> well_ms{0};
    std::uint64_t online_us = 0; // Of the first session. Written once, before `online`.
    std::atomic<bool> online{false};
};

// Whether somebody talks with the robot. A robot that is offline or shows an error is not busy.
bool busy(app::Expression expression) noexcept;

// The robot in three numbers, for whoever judges its health.
struct Vitals {
    bool audio{};                              // Samples move in both directions right now.
    std::uint32_t faults{};                    // Of the audio since the start. It only grows.
    std::optional<hal::MonotonicTime> ready{}; // The first session with the server.
};
// From any task and without waiting. A few loads.
Vitals vitals(const Shared &shared, const app::RemoteVoice &remote,
              hal::MonotonicTime now) noexcept;

// The radio comes last: after the result of the first start of the audio, good or bad. A start that
// never ends does not keep the robot offline, so there is a limit.
bool radio_may_start(const Shared &shared, hal::MonotonicTime since,
                     hal::MonotonicTime now) noexcept;

// What the server may ask of the robot itself, for the session task.
class Controls final : public tools::Device {
  public:
    explicit Controls(Shared &shared) noexcept : shared_(shared) {}
    tools::State state() const noexcept override;
    void set_volume(std::uint8_t percent, std::uint32_t job) noexcept override;
    std::uint32_t done() const noexcept override;
    tools::Tuning &tuning() noexcept override { return shared_.tuning; }
    bool talking() const noexcept override;

  private:
    Shared &shared_;
};

// The session on a network that comes and goes. A turn starts with the button or
// with a wake phrase. The phrase itself is not uploaded, but what follows it is.
class Conversation {
  public:
    // Without a bearer it never connects and shows an error. Without sound it shows an error too,
    // refuses the button and ends the turn. The observer hears of each change once: `audio_failed`
    // with the step, and `audio_back`. `codec_doubted` comes once, see Shared::doubted.
    Conversation(const app::Link::Ports &ports, const app::Link::Config &config,
                 app::Link::Random random, Shared &shared);

    // One pass, every few milliseconds. `way` names the state of the way to the server, as in
    // Link::follow. `wifi` tells a missing Wi-Fi from a missing internet while there is no way.
    void poll(std::uint32_t way, bool wifi = false) noexcept;
    // True after a refused connection, now and then while it lasts. A wrong clock can be the
    // reason, so somebody should ask for the time.
    bool doubts_time() noexcept;

    // Says goodbye if there is a session. Poll until stopped.
    void stop() noexcept;
    // Also true if the socket does not close within the limit. Then nobody may destroy this.
    bool stopped() const noexcept;

    const app::Link &link() const noexcept { return link_; }

  private:
    // The upload starts this long before the end of the block that made the hit. A hit comes 185 to
    // 445 ms after the end of the phrase (docs/evidence/FW-013.md). Who speaks on without a pause
    // loses at most a few sounds, and the end of the phrase may be heard too, which the server
    // ignores as a name. An upload can go back 500 ms at most.
    static constexpr std::uint64_t back_reach = 16 * 400;
    static constexpr bool quiet = false; // True for a robot that shows its cues but never beeps.

    void watch_sound(Shared::Sound sound) noexcept;
    void take_wake(std::uint32_t wake) noexcept;
    cues::Way reach(std::uint32_t way, bool wifi) const noexcept;
    void tell(cues::Way way, cues::By attempt) noexcept;

    const hal::MonotonicClock &clock_;
    app::Voice &voice_;
    app::Observer &observer_;
    Shared &shared_;
    const bool allowed_;
    bool broken_ = false;  // The sound, as last told.
    bool doubted_ = false; // As last told.
    Controls controls_{shared_};
    tools::Registry tools_{controls_};
    app::Link link_;
    app::Mood mood_;
    cues::Explicit cues_{quiet};
    std::uint32_t presses_ = 0;
    std::uint64_t doubt_us_ = 0; // Not before this time.
    std::uint64_t stop_us_ = 0;
    bool stopping_ = false;
};

// Everything of the audio task.
class AudioPart {
  public:
    AudioPart(audio::driver::Duplex &duplex, const hal::MonotonicClock &clock,
              app::RemoteVoice &remote, Shared &shared, diag::Recorder *recorder,
              wake::Queue *ears = nullptr) noexcept
        : duplex_(duplex), clock_(clock), remote_(remote), shared_(shared), sound_(duplex, clock),
          voice_(clock, sound_, tail, recorder, ears) {}

    // Blocks for up to 1.5 s. After a failure `poll` tries again: three times 5 s apart, and then
    // once a minute, until the audio has run for a minute. The error face stays in between.
    audio::driver::Outcome start() noexcept;
    // After each wait on the I2S port.
    void poll() noexcept;
    // Blocks for up to 0.3 s. The session has to be stopped, because its calls fail from here on.
    template <typename Wait> void stop(Wait wait) noexcept {
        voice_.close();
        for (int i = 0; i < 10 && !voice_.closed(); ++i) {
            wait();
            voice_.poll();
        }
        shared_.sound.store(Shared::Sound::off, std::memory_order_relaxed);
        shared_.loudness.store(0, std::memory_order_relaxed);
        duplex_.stop();
        voice_.poll(); // The results of what the driver gave up.
    }
    bool closed() const noexcept { return voice_.closed(); }

  private:
    // As in the sim, until FW-013 measures it.
    static constexpr hal::SampleDuration tail{16 * Shared::first_tuning[1]};
    // A start blocks for up to 1.5 s, and the session fails its calls so long. In between it needs
    // enough time to go online.
    static constexpr std::uint64_t retry_us = 5'000'000;
    static constexpr std::uint64_t slow_retry_us = 60'000'000;
    static constexpr unsigned quick_retries = 3;

    void fail(audio::driver::Step step) noexcept;
    void tune() noexcept;
    bool codec_lost() noexcept;

    audio::driver::Duplex &duplex_;
    const hal::MonotonicClock &clock_;
    app::RemoteVoice &remote_;
    Shared &shared_;
    BoardSound sound_;
    app::VoicePath voice_;
    std::uint64_t started_us_ = 0; // The end of the latest start, good or bad.
    unsigned retries_ = 0;         // Since the audio last ran for a minute.
};

// The wake phrases. It only exists if there are models.
class WakePart {
  public:
    // The models learned the level of the old firmware: three times the microphone, saturated and
    // without noise suppression. The capture comes without the speech gain, so a new speech gain
    // does not change what the models hear.
    static constexpr unsigned gain = 3;

    WakePart(wake::Engine &engine, const wake::Rules &rules, wake::Queue &ears,
             const hal::MonotonicClock &clock, Shared &shared) noexcept;

    // Takes what has come, up to the first hit, and gives the hit to the session.
    std::optional<wake::Hit> poll() noexcept;
    wake::Detector &detector() noexcept { return detector_; }

  private:
    void tune() noexcept;

    wake::Queue &ears_;
    const wake::Rules rules_; // As the models came.
    const unsigned models_;
    wake::Detector detector_;
    Shared &shared_;
};

// Button, eyes, light, volume and battery. The board is up and lit already.
//
// A press lights the screen at once. A tap talks when the button comes up again, and a hold turns
// the volume. The screen and its renderer sleep together after five minutes without a person.
class FrontPart {
  public:
    // What the front works with besides button and panel.
    struct Board {
        board::BringUp &bring_up;
        board::Panel &panel;
        audio::driver::Es8388 &codec;
        power::Supply &supply;
    };
    FrontPart(const Board &board, const hal::MonotonicClock &clock, ui::StripPool &pool,
              std::uint32_t seed, Shared &shared) noexcept
        : board_(board), clock_(clock), shared_(shared), button_(board.bring_up, clock),
          display_(board.panel, clock, pool),
          face_(display_, clock, pool, {board.panel.shape().width(), board.panel.shape().height()},
                seed),
          screen_(clock.now()) {}

    // Every 2 ms, so that a new expression is complete within 50 ms. Every 10 ms is enough while it
    // rests.
    void poll() noexcept;
    bool resting() const noexcept { return light_ == power::Light::off; }
    const std::optional<power::Charge> &charge() const noexcept { return battery_.charge(); }
    // The codec has shown once that its registers can be read back. Until then, and after
    // Shared::doubted, only a missing answer counts as a fault.
    bool codec_known() const noexcept { return codec_known_; }
    // Poll until it returns true.
    bool close() noexcept;

  private:
    static constexpr std::uint64_t volume_shown_us = 2'500'000;
    static constexpr std::uint64_t battery_shown_us = 5'000'000;
    static constexpr std::uint64_t battery_stale_us = 60'000'000; // Without a good sample.
    static constexpr std::uint64_t warning_shown_us = 8'000'000;
    static constexpr std::uint64_t retry_us = 1'000'000; // Of a codec that does not answer.
    static constexpr std::uint64_t check_every_us = power::Battery::sample_us;
    static constexpr unsigned lost_after = 2; // In a row. One can be a disturbed transfer.

    // Everything in the picture.
    struct View {
        app::Expression expression{app::Expression::neutral};
        cues::Notice notice{cues::Notice::none};
        std::uint8_t volume = 0; // Zero hides it.
        bool warning = false;
        ui::Battery battery{ui::Battery::hidden};
        std::uint8_t percent = 0;
        bool operator==(const View &other) const noexcept;
    };

    void pressed(const hal::ButtonEvent &event) noexcept;
    void turn_volume(std::uint64_t now) noexcept;
    void obey(std::uint64_t now) noexcept;
    void apply_volume(std::uint64_t now) noexcept;
    void watch_codec(std::uint64_t now) noexcept;
    void watch_battery(hal::MonotonicTime now) noexcept;
    void watch_people(hal::MonotonicTime now) noexcept;
    void set_light(hal::MonotonicTime now) noexcept;
    View look(std::uint64_t now) const noexcept;
    void show(const View &view) noexcept;

    const Board board_;
    const hal::MonotonicClock &clock_;
    Shared &shared_;
    ButtonPort button_;
    PanelDisplay display_;
    app::EyesFace face_;
    power::Screen screen_;
    power::TalkButton key_;
    power::Battery battery_;
    power::Light light_ = power::Light::on;
    std::optional<View> shown_{};
    std::optional<std::uint8_t> applied_{}; // The volume in the codec that runs.
    std::uint32_t start_ = 0;               // Of the audio, as `applied_` and the checks know it.
    unsigned bad_checks_ = 0;               // In a row.
    bool codec_known_ = false;
    std::uint64_t check_us_ = 0;   // The next one.
    std::uint32_t asked_ = 0;      // The latest one taken from Shared.
    std::uint32_t pressed_ms_ = 0; // The button, for the last time.
    bool reading_ = false;
    bool warned_ = false; // Once for each time that the battery gets low.
    std::uint32_t heard_ = 0;
    std::uint64_t reads_ = 0;
    std::uint64_t codec_us_ = 0;    // Not before this time.
    std::uint64_t sample_us_ = 0;   // The next one.
    std::uint64_t measured_us_ = 0; // The latest good one.
    std::uint64_t volume_until_us_ = 0;
    std::uint64_t battery_until_us_ = 0;
    std::uint64_t warning_until_us_ = 0;
};

} // namespace mikrobi::ports

#endif
