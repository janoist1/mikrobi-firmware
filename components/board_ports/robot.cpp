#include "mikrobi/ports/robot.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

#include "mikrobi/cues/texts.hpp"

namespace mikrobi::ports {
using hal::Status;

namespace {
constexpr std::uint64_t doubt_again_us = 300'000'000;
constexpr std::uint64_t stop_limit_us = 2'000'000;
constexpr std::uint64_t audio_limit_us = 3'000'000; // A start of the audio takes 1.5 s at most.
constexpr std::uint32_t block = std::tuple_size_v<wake::Block>;
static_assert(Shared::first_tuning[0] * 256 / 100 == BoardSound::speech_gain_q8);
constexpr std::uint32_t still_ms = 200; // Of the audio task, which passes every 10 ms.

constexpr std::array<tools::Knob, wake::max_models> phrases{tools::Knob::wake_a,
                                                            tools::Knob::wake_b};

// Never zero, which would hide the phrase.
std::uint16_t permille(float cutoff) noexcept {
    return static_cast<std::uint16_t>(std::clamp(std::lround(cutoff * 1000), 1L, 1000L));
}
std::uint32_t milliseconds(std::uint64_t us) noexcept {
    return static_cast<std::uint32_t>(us / 1000);
}
} // namespace

bool busy(app::Expression expression) noexcept {
    switch (expression) {
    case app::Expression::neutral:
    case app::Expression::sleeping:
    case app::Expression::error:
        return false;
    default:
        return true;
    }
}

Vitals vitals(const Shared &shared, const app::RemoteVoice &remote,
              hal::MonotonicTime now) noexcept {
    Vitals result;
    // Catches an audio task that hangs, which can report nothing itself. It may have
    // passed after the caller took the time, which gives a huge difference.
    const bool running = shared.sound.load(std::memory_order_acquire) == Shared::Sound::running;
    const auto still = milliseconds(now.us) - shared.well_ms.load(std::memory_order_relaxed);
    result.audio = running && (still <= still_ms || still > UINT32_MAX / 2);
    result.faults = shared.faults.load(std::memory_order_relaxed) + remote.timeouts();
    if (shared.online.load(std::memory_order_acquire)) {
        result.ready = hal::MonotonicTime{shared.online_us};
    }
    return result;
}

bool radio_may_start(const Shared &shared, hal::MonotonicTime since,
                     hal::MonotonicTime now) noexcept {
    return shared.sound.load(std::memory_order_acquire) != Shared::Sound::off ||
           now.us - since.us >= audio_limit_us;
}

tools::State Controls::state() const noexcept {
    tools::State state;
    state.volume = shared_.applied.load(std::memory_order_relaxed);
    const auto battery = shared_.battery.load(std::memory_order_relaxed);
    if (battery != Shared::unmeasured) {
        state.battery = static_cast<std::uint8_t>(battery % Shared::external);
        state.charging = battery >= Shared::external;
    }
    return state;
}

void Controls::set_volume(std::uint8_t percent, std::uint32_t job) noexcept {
    shared_.asked.store(job << 8U | percent, std::memory_order_relaxed);
}

std::uint32_t Controls::done() const noexcept {
    return shared_.obeyed.load(std::memory_order_acquire);
}

bool Controls::talking() const noexcept {
    return busy(shared_.expression.load(std::memory_order_relaxed));
}

Conversation::Conversation(const app::Link::Ports &ports, const app::Link::Config &config,
                           app::Link::Random random, Shared &shared)
    : clock_(ports.clock), voice_(ports.voice), observer_(ports.observer), shared_(shared),
      allowed_(!config.bearer.empty()),
      link_({ports.network, ports.clock, ports.voice, ports.observer, ports.tx, ports.rx,
             ports.recorder, &tools_},
            config, std::move(random)) {}

void Conversation::watch_sound(Shared::Sound sound) noexcept {
    if (!doubted_ && shared_.doubted.load(std::memory_order_relaxed)) {
        doubted_ = true;
        observer_.note({clock_.now().us, "codec_doubted", 0, 0, 0});
    }
    if (sound == Shared::Sound::off || broken_ == (sound == Shared::Sound::failed)) {
        return;
    }
    broken_ = !broken_;
    const auto step = shared_.fault.load(std::memory_order_relaxed);
    observer_.note({clock_.now().us, broken_ ? "audio_failed" : "audio_back", 0, 0,
                    broken_ ? static_cast<int>(step) : 0});
}

// The session trails the capture clock by a pass, so the wake may be a little ahead of it.
void Conversation::take_wake(std::uint32_t wake) noexcept {
    constexpr std::uint32_t blocks = UINT32_MAX / 2; // Where the number of a block wraps.
    const auto heard = voice_.heard();
    const auto passed = (static_cast<std::uint32_t>(heard / block) - wake / 2) & blocks;
    const auto back = back_reach + (passed > blocks / 2 ? 0 : std::uint64_t{passed} * block);
    link_.detected(wake % 2 == 0 ? session::Detector::model_a : session::Detector::model_b,
                   heard - std::min(heard, back));
}

cues::Way Conversation::reach(std::uint32_t way, bool wifi) const noexcept {
    using cues::Way;
    if (!allowed_) {
        return Way::no_setup;
    }
    if (link_.online()) {
        return Way::open;
    }
    if (way == 0) {
        return wifi ? Way::no_internet : Way::no_wifi;
    }
    return link_.denied() ? Way::refused : Way::no_server;
}

// After the pass of the link, so that the cue comes behind what the link did to the voice.
void Conversation::tell(cues::Way way, cues::By attempt) noexcept {
    using cues::By;
    using session::Phase;
    const auto &counts = link_.counts();
    const auto phase = link_.state().phase;
    cues::Facts facts;
    facts.way = way;
    facts.attempt = attempt;
    facts.opener = link_.resuming() || link_.stopped() ? By::itself
                   : link_.doubtful()                  ? By::phrase
                                                       : By::button;
    facts.opening = phase == Phase::queued || phase == Phase::reserved || phase == Phase::capture ||
                    link_.reopening();
    facts.working = !facts.opening && phase != Phase::idle && phase != Phase::waiting;
    facts.thinking = phase == Phase::thinking;
    facts.questions = counts.questions;
    facts.empty = counts.empty;
    facts.failed = counts.failed + counts.busy + counts.expired + counts.speech_lost;
    facts.broken = counts.broken;
    facts.replies = counts.sounded;
    const auto now = clock_.now().us;
    const auto signal = cues_.step(facts, now);
    if (signal.cue) {
        voice_.cue(*signal.cue);
    }
    const bool error = !allowed_ || broken_ || cues::error(signal.notice);
    const auto expression = mood_.read(link_, now);
    shared_.notice.store(signal.notice, std::memory_order_relaxed);
    shared_.expression.store(error ? app::Expression::error : expression,
                             std::memory_order_relaxed);
}

void Conversation::poll(std::uint32_t way, bool wifi) noexcept {
    link_.follow(allowed_ ? way : 0);
    const auto sound = shared_.sound.load(std::memory_order_acquire);
    watch_sound(sound);
    auto attempt = cues::By::itself;
    const auto presses = shared_.presses.load(std::memory_order_acquire);
    if (presses != presses_) {
        presses_ = presses; // Two presses in one pass are one.
        attempt = link_.online() ? attempt : cues::By::button;
        if (sound == Shared::Sound::running) {
            link_.talk(milliseconds(clock_.now().us) -
                       shared_.pressed_ms.load(std::memory_order_relaxed));
        }
    }
    // What the session cannot take now is forgotten, because a late start surprises.
    const auto wake = shared_.wake.exchange(0, std::memory_order_relaxed);
    if (wake != 0 && sound == Shared::Sound::running) {
        if (!link_.online() && attempt == cues::By::itself) {
            attempt = cues::By::phrase;
        }
        take_wake(wake);
    }
    if (sound != Shared::Sound::running) {
        link_.fail(); // Also a turn that the server asked for.
    }
    link_.poll();
    if (link_.online() && !shared_.online.load(std::memory_order_relaxed)) {
        shared_.online_us = clock_.now().us;
        shared_.online.store(true, std::memory_order_release);
    }
    tell(reach(way, wifi), attempt);
}

bool Conversation::doubts_time() noexcept {
    const auto now = clock_.now().us;
    if (!link_.denied() || now < doubt_us_) {
        return false;
    }
    doubt_us_ = now + doubt_again_us;
    return true;
}

void Conversation::stop() noexcept {
    if (!stopping_) {
        stopping_ = true;
        stop_us_ = clock_.now().us;
        link_.stop();
    }
}

bool Conversation::stopped() const noexcept {
    return stopping_ && (link_.closed() || clock_.now().us - stop_us_ >= stop_limit_us);
}

audio::driver::Outcome AudioPart::start() noexcept {
    const auto outcome = duplex_.start();
    if (!outcome.ok()) {
        shared_.fault.store(outcome.step, std::memory_order_relaxed);
        shared_.faults.fetch_add(1, std::memory_order_relaxed);
    }
    if (outcome.ok()) {
        shared_.starts.fetch_add(1, std::memory_order_relaxed);
    }
    // Before `running`, which `vitals` reads with it.
    shared_.well_ms.store(milliseconds(clock_.now().us), std::memory_order_relaxed);
    shared_.sound.store(outcome.ok() ? Shared::Sound::running : Shared::Sound::failed,
                        std::memory_order_release);
    started_us_ = clock_.now().us;
    return outcome;
}

void AudioPart::fail(audio::driver::Step step) noexcept {
    shared_.faults.fetch_add(1, std::memory_order_relaxed);
    shared_.fault.store(step, std::memory_order_relaxed);
    shared_.sound.store(Shared::Sound::failed, std::memory_order_release);
}

// The voice refuses while it listens or sounds, and the face covers the time in between.
void AudioPart::tune() noexcept {
    using tools::Knob;
    auto &tuning = shared_.tuning;
    const auto gain = tuning.wanted(Knob::speech_gain);
    const auto hold = tuning.wanted(Knob::hold);
    if ((tuning.settled(Knob::speech_gain) && tuning.settled(Knob::hold)) ||
        busy(shared_.expression.load(std::memory_order_relaxed)) ||
        !voice_.tune(static_cast<std::uint16_t>(gain * 256U / 100U), {hold * 16U})) {
        return;
    }
    tuning.took(Knob::speech_gain, gain);
    tuning.took(Knob::hold, hold);
}

// A codec that was reset is silent, so nothing is worth waiting for. One that does not answer may
// only have lost its bus and still sound, so a reply that plays or is on its way comes first.
bool AudioPart::codec_lost() noexcept {
    if (shared_.lost.load(std::memory_order_acquire) !=
        shared_.starts.load(std::memory_order_relaxed)) {
        return false;
    }
    if (shared_.reset.load(std::memory_order_relaxed)) {
        // Wrong again after all quick restarts. Then rather the check is wrong than the sound.
        if (retries_ >= quick_retries) {
            shared_.doubted.store(true, std::memory_order_relaxed);
        }
        return !shared_.doubted.load(std::memory_order_relaxed);
    }
    if (!sound_.idle()) {
        return false;
    }
    const auto expression = shared_.expression.load(std::memory_order_relaxed);
    return expression != app::Expression::thinking && expression != app::Expression::buffering &&
           expression != app::Expression::speaking;
}

// A transfer that stands still, or a codec that has stopped, only comes back with a restart. That
// blocks for up to 1.7 s, but there is no sound to disturb. A turn ends with the usual error.
void AudioPart::poll() noexcept {
    remote_.serve(voice_);
    shared_.loudness.store(voice_.loudness(), std::memory_order_relaxed);
    tune();
    const auto health = duplex_.poll();
    if (health == Status::ok) {
        const auto now = clock_.now().us;
        shared_.well_ms.store(milliseconds(now), std::memory_order_relaxed);
        if (codec_lost()) {
            fail(audio::driver::Step::codec_lost);
            duplex_.stop(); // The next passes end what is left, as after a stopped transfer.
        } else if (now - started_us_ >= slow_retry_us) {
            retries_ = 0;
        }
        return;
    }
    if (health == Status::io_error &&
        shared_.sound.load(std::memory_order_relaxed) == Shared::Sound::running) {
        fail(audio::driver::Step::done);
    }
    const auto wait = retries_ < quick_retries ? retry_us : slow_retry_us;
    if (clock_.now().us - started_us_ < wait || !sound_.idle() || !sound_.capture_idle()) {
        return;
    }
    duplex_.stop();
    sound_.playback().poll(); // The driver starts only after all its results are taken.
    ++retries_;
    start();
}

WakePart::WakePart(wake::Engine &engine, const wake::Rules &rules, wake::Queue &ears,
                   const hal::MonotonicClock &clock, Shared &shared) noexcept
    : ears_(ears), rules_(rules), models_(engine.models()), detector_(engine, rules, gain, clock),
      shared_(shared) {
    shared_.tuning.offer(tools::Knob::wake_gain, gain * 100);
    for (unsigned model = 0; model < models_; ++model) {
        shared_.tuning.offer(phrases[model], permille(rules_[model].cutoff));
    }
}

void WakePart::tune() noexcept {
    auto &tuning = shared_.tuning;
    using tools::Knob;
    if ((tuning.settled(Knob::wake_gain) && tuning.settled(Knob::wake_a) &&
         tuning.settled(Knob::wake_b)) ||
        busy(shared_.expression.load(std::memory_order_relaxed))) {
        return;
    }
    const auto loud = tuning.wanted(tools::Knob::wake_gain);
    detector_.set_gain(loud / 100U);
    tuning.took(tools::Knob::wake_gain, loud);
    for (unsigned model = 0; model < models_; ++model) {
        const auto wanted = tuning.wanted(phrases[model]);
        // The value of the image is exactly that of its model, without the rounding.
        detector_.set_cutoff(model, wanted == tuning.factory(phrases[model])
                                        ? rules_[model].cutoff
                                        : static_cast<float>(wanted) / 1000.0F);
        tuning.took(phrases[model], wanted);
    }
}

std::optional<wake::Hit> WakePart::poll() noexcept {
    tune();
    std::optional<wake::Hit> hit;
    for (const wake::Queue::Heard *heard = nullptr; !hit && (heard = ears_.front()) != nullptr;) {
        hit = detector_.hear(heard->first, heard->pcm);
        ears_.pop();
    }
    if (hit) {
        shared_.heard.fetch_add(1, std::memory_order_relaxed);
        shared_.wake.store(static_cast<std::uint32_t>(hit->end / block) * 2 + hit->model,
                           std::memory_order_relaxed);
    }
    return hit;
}

void FrontPart::pressed(const hal::ButtonEvent &event) noexcept {
    reading_ = false;
    if (event.result.status != Status::ok) {
        return;
    }
    if (event.edge == hal::ButtonEdge::pressed) {
        key_.press(event.observed_at);
        pressed_ms_ = milliseconds(event.observed_at.us);
        const auto now = clock_.now();
        screen_.touch(now);
        battery_until_us_ = now.us + battery_shown_us;
    } else if (key_.release(event.observed_at)) {
        shared_.pressed_ms.store(pressed_ms_, std::memory_order_relaxed);
        shared_.presses.fetch_add(1, std::memory_order_release);
    }
}

// The front is the only one that changes the volume after the start.
void FrontPart::turn_volume(std::uint64_t now) noexcept {
    if (const auto volume = key_.turn(shared_.volume.load(std::memory_order_relaxed), {now})) {
        shared_.volume.store(*volume, std::memory_order_relaxed);
        volume_until_us_ = now + volume_shown_us;
        screen_.touch({now});
    }
}

void FrontPart::obey(std::uint64_t now) noexcept {
    const auto asked = shared_.asked.load(std::memory_order_relaxed);
    if (asked == asked_) {
        return;
    }
    asked_ = asked;
    const auto percent = static_cast<std::uint8_t>(asked & 0xffU);
    shared_.volume.store(std::clamp(percent, power::softest, power::loudest),
                         std::memory_order_relaxed);
    volume_until_us_ = now + volume_shown_us;
    screen_.touch({now});
}

// About a millisecond on the I2C bus after each change. Again after each start of the codec,
// because the start may have written the volume from before.
void FrontPart::apply_volume(std::uint64_t now) noexcept {
    if (shared_.sound.load(std::memory_order_acquire) != Shared::Sound::running) {
        applied_.reset();
        return;
    }
    const auto start = shared_.starts.load(std::memory_order_relaxed);
    if (start != start_) { // Also after a restart that this task has slept through.
        start_ = start;
        applied_.reset();
        bad_checks_ = 0;
    }
    const auto volume = shared_.volume.load(std::memory_order_relaxed);
    if (applied_ != volume) {
        if (now < codec_us_) {
            return;
        }
        if (board_.codec.attenuate(power::attenuation(volume)) != Status::ok) {
            applied_.reset(); // One side may have it, so the old volume needs a write too.
            codec_us_ = now + retry_us;
            return;
        }
        applied_ = volume;
        shared_.applied.store(volume, std::memory_order_relaxed); // Before `obeyed`.
    }
    shared_.obeyed.store(asked_ >> 8U, std::memory_order_release);
}

// The I2S port runs on without a codec, so somebody has to ask it. About 2 ms on the I2C bus. A
// chip that has never read back as written cannot be judged by its registers, nor can one that
// restarts did not cure.
void FrontPart::watch_codec(std::uint64_t now) noexcept {
    if (now < check_us_ ||
        shared_.sound.load(std::memory_order_acquire) != Shared::Sound::running) {
        return;
    }
    check_us_ = now + check_every_us;
    const auto status = board_.codec.check();
    const bool wrong = status == Status::unavailable; // It answers, but with other values.
    if (status == Status::ok ||
        (wrong && (!codec_known_ || shared_.doubted.load(std::memory_order_relaxed)))) {
        codec_known_ = codec_known_ || status == Status::ok;
        if (bad_checks_ >= lost_after) { // It is back before the audio had to act.
            shared_.lost.store(0, std::memory_order_relaxed);
        }
        bad_checks_ = 0;
    } else if (++bad_checks_ >= lost_after) {
        shared_.reset.store(wrong, std::memory_order_relaxed);
        shared_.lost.store(start_, std::memory_order_release); // Too late if it has a new start.
    }
}

void FrontPart::watch_battery(hal::MonotonicTime now) noexcept {
    if (now.us >= sample_us_) {
        sample_us_ = now.us + power::Battery::sample_us;
        const auto before = battery_.charge();
        power::Sample sample;
        if (board_.supply.read(sample) && battery_.add(sample)) {
            measured_us_ = now.us;
        } else if (now.us - measured_us_ >= battery_stale_us) {
            battery_.forget();
            shared_.battery.store(Shared::unmeasured, std::memory_order_relaxed);
        }
        if (const auto &measured = battery_.charge()) {
            shared_.battery.store(
                static_cast<std::uint8_t>(measured->percent +
                                          (measured->external ? Shared::external : 0)),
                std::memory_order_relaxed);
        }
        if (before && battery_.charge() && before->external != battery_.charge()->external) {
            screen_.touch(now);
            battery_until_us_ = now.us + battery_shown_us;
        }
    }
    const auto &known = battery_.charge();
    if (!known || !known->low) {
        warned_ = warned_ && !known; // An unknown battery may still be low.
        warning_until_us_ = 0;
    } else if (!warned_ && light_ == power::Light::on) { // Somebody may see it then.
        warned_ = true;
        warning_until_us_ = now.us + warning_shown_us;
    }
}

void FrontPart::watch_people(hal::MonotonicTime now) noexcept {
    const auto heard = shared_.heard.load(std::memory_order_relaxed);
    const bool told = shared_.notice.load(std::memory_order_relaxed) != cues::Notice::none;
    if (heard != heard_ || told || busy(shared_.expression.load(std::memory_order_relaxed))) {
        heard_ = heard;
        screen_.touch(now);
    }
}

// The panel keeps its picture in the dark, so the eyes are there before they are drawn again.
void FrontPart::set_light(hal::MonotonicTime now) noexcept {
    const auto light = screen_.light(now);
    if (light == light_ || board_.bring_up.set_light(power::brightness(light)) != Status::ok) {
        return;
    }
    if (light == power::Light::off) {
        face_.sleep();
    } else if (light_ == power::Light::off) {
        face_.wake();
    }
    light_ = light;
}

bool FrontPart::View::operator==(const View &other) const noexcept {
    return expression == other.expression && notice == other.notice && volume == other.volume &&
           warning == other.warning && battery == other.battery && percent == other.percent;
}

FrontPart::View FrontPart::look(std::uint64_t now) const noexcept {
    View view;
    view.expression = shared_.expression.load(std::memory_order_relaxed);
    if (light_ != power::Light::on && view.expression == app::Expression::neutral) {
        view.expression = app::Expression::sleeping;
    }
    view.notice = shared_.notice.load(std::memory_order_relaxed);
    view.volume = now < volume_until_us_ ? shared_.volume.load(std::memory_order_relaxed) : 0;
    view.warning = now < warning_until_us_;
    const auto &known = battery_.charge();
    if (known && (known->low || now < battery_until_us_)) {
        view.battery = known->low        ? ui::Battery::low
                       : known->external ? ui::Battery::external
                                         : ui::Battery::normal;
        view.percent = known->percent;
    }
    return view;
}

void FrontPart::show(const View &view) noexcept {
    constexpr auto title = cues::texts::volume;
    std::array<char, title.size() + 4> text{}; // Up to "100%".
    app::EyesFace::Notice notice{cues::caption(view.notice), {}, view.battery, view.percent};
    if (view.volume != 0) {
        std::copy(title.begin(), title.end(), text.begin());
        auto size = title.size();
        for (int unit = view.volume < 100 ? 10 : 100; unit > 0; unit /= 10) { // Never below 10.
            text[size++] = static_cast<char>('0' + view.volume / unit % 10);
        }
        text[size++] = '%';
        notice.line = {text.data(), size};
    } else if (view.warning) {
        notice.line = cues::texts::low_battery;
    }
    face_.show(view.expression, notice);
}

void FrontPart::poll() noexcept {
    if (!reading_) {
        reading_ = button_.next({{{1}, ++reads_}, {{UINT64_MAX}}},
                                {this, [](void *self, const hal::ButtonEvent &event) noexcept {
                                     static_cast<FrontPart *>(self)->pressed(event);
                                 }}) == Status::ok;
    }
    button_.poll();
    const auto now = clock_.now();
    turn_volume(now.us);
    obey(now.us);
    apply_volume(now.us);
    watch_codec(now.us);
    watch_people(now);
    watch_battery(now);
    set_light(now);
    const auto next = look(now.us);
    if (!shown_ || !(*shown_ == next)) {
        shown_ = next;
        show(next);
    }
    app::dress(face_, shared_.tuning);
    face_.sound(shared_.loudness.load(std::memory_order_relaxed));
    face_.poll();
}

bool FrontPart::close() noexcept {
    button_.cancel({1});
    button_.poll();
    const bool dark = face_.close();
    face_.poll();
    return dark && !reading_;
}

} // namespace mikrobi::ports
