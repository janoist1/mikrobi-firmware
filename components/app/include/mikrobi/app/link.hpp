#ifndef MIKROBI_APP_LINK_HPP
#define MIKROBI_APP_LINK_HPP

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include "mikrobi/app/events.hpp"
#include "mikrobi/app/line.hpp"
#include "mikrobi/app/marker.hpp"
#include "mikrobi/app/voice.hpp"
#include "mikrobi/session/limits.hpp"
#include "mikrobi/tools/registry.hpp"
#include "mikrobi/wss/client.hpp"

namespace mikrobi::app {

// The only class that knows the socket client (FW-017) and the turn owner (FW-020). A change of
// either header stops here.
//
// Order inside one poll:
//  1. The client polls. Its hooks run here, in the order of the completions. Fences and mutes take
//     effect at once, but nothing is written, because the hooks must not call back into the client.
//  2. Transport loss, then the turn timer.
//  3. The outbox moves to the client, first in, first out. A nonempty outbox blocks the turn.
//  4. Playback, the queued start and the upload run while the writer has room.
//  5. The tools say one thing if it has room left, so they never hold up a turn.
class Link final : private wss::Session, private session::Speaker {
  public:
    struct Config {
        hal::TlsEndpoint endpoint;
        std::string bearer;
        std::string board = "sim";
        std::string build = "sim";
        wire::Durations up_ms{{20, 60}, 2};
        wire::Durations down_ms{{20, 60}, 2};
        bool resume = true;  // Offer the previous session after a reconnect.
        bool follow = true;  // Reopen the microphone when the server asks to listen.
        bool manual = false; // Push to talk: only the user or a timeout ends the capture.
    };
    // Fill with unpredictable bytes. A scenario may inject a seeded generator.
    using Random = std::function<bool(std::uint8_t *, std::size_t)>;

    static constexpr std::uint64_t refused_retry_us = 300'000'000;

    struct Ports {
        hal::Network &network;
        const hal::MonotonicClock &clock;
        Voice &voice;
        Observer &observer;
        wss::Slot tx;
        wss::Slot rx;
        diag::Recorder *recorder = nullptr;
        tools::Registry *tools = nullptr; // Offered to the server if there is one.
    };
    Link(const Ports &ports, Config config, Random random);
    ~Link() override = default;

    void start() noexcept { client_.start(); }
    void poll() noexcept;
    // Cancel a live turn, say goodbye and close. Poll until closed.
    void stop() noexcept;
    bool closed() const noexcept;
    // Instead of start, for a network that comes and goes. The number names one state of the way to
    // the server, zero for none. Without a way the session ends at once, because nobody would hear
    // a goodbye. Every other change starts over, also after a denial, and offers the session again.
    // While the way stays, a server that refuses or has no valid certificate is asked again every
    // `refused_retry_us`, because somebody may repair it. Nothing else does that sooner, not even
    // the button.
    void follow(std::uint32_t way) noexcept;
    // Lose the connection on purpose. The client reconnects on its own.
    // Like the intents below: false if it had no effect.
    bool drop() noexcept;

    // The talk button. Opens a turn, ends the capture, or stops the reply and opens the next turn.
    // It acts when it comes up, but the speech of a new turn starts when it went down, `held_ms`
    // ago. Who presses it soon after a wake phrase was only not sure that the robot listens, so the
    // capture goes on.
    bool talk(std::uint32_t held_ms = 0) noexcept;
    bool finish() noexcept;
    bool cancel() noexcept;
    // The microphone or the speaker is gone, so whatever turn there is ends.
    void fail() noexcept;
    // An injected wake. It never comes from a detector, whatever source the scenario names.
    bool wake(session::Detector source, bool greeting) noexcept;
    // A detector heard its phrase. The upload starts at `from` on the capture clock.
    bool detected(session::Detector source, std::uint64_t from) noexcept {
        return offer({session::Wake{turn_.tag(), source, false}, from, true});
    }

    bool online() const noexcept { return turn_.state().online; }
    // Also during such another attempt, until it has a result.
    bool denied() const noexcept { return client_.state() == wss::State::denied || retrying_; }
    const session::State &state() const noexcept { return turn_.state(); }
    // The turn is over and the server has asked to listen on, but a new tuning comes first.
    bool reopening() const noexcept { return advice_.has_value(); }
    // The latest start came from the advice of the server and not from the user.
    bool resuming() const noexcept { return resuming_; }
    // It came from the press that stopped a reply. Maybe the user only wanted silence.
    bool stopped() const noexcept { return stopped_; }
    // It came from a detector, which may be wrong, and nobody has pressed the button since.
    bool doubtful() const noexcept { return doubtful_; }
    std::uint64_t next_due() const noexcept;

    struct Counts {
        std::uint32_t sessions{}, resumed{}, disconnects{}, completed{}, settled_cancels{};
        std::uint32_t cancels{}, peer_cancels{}, uploads{}, packets_up{}, packets_down{};
        std::uint32_t transcripts{}, scripted_wakes{}, withdrawn_opens{}, aborts{}, recoverable{};
        std::uint32_t detector_wakes{};
        std::uint32_t speech_lost{}; // Captures that ended because the writer was too slow.
        std::uint32_t last_close{};  // The code of the last close that the robot decided.
        // `completed` counts the outcome ok only. The others ended by turn_end as well.
        std::uint32_t empty{}, busy{}, expired{}, failed{};
        std::uint32_t broken{};    // Turns that ended without turn_end, unless the user wanted it.
        std::uint32_t questions{}; // Uploads that ended, but not because nobody spoke.
        std::uint32_t sounded{};   // Reply streams whose first block reached the device.
    };
    const Counts &counts() const noexcept { return counts_; }
    const wss::Counts &transport() const noexcept { return client_.counts(); }

  private:
    static constexpr std::uint64_t unsure_us = 1'500'000; // After a wake phrase.
    // How long listening on waits for a new tuning. The parts look every 10 ms, and nothing is
    // heard in the hold after the reply anyway.
    static constexpr std::uint64_t retune_us = 200'000;
    static constexpr std::uint64_t mark_reach = 8000; // PROTOCOL.md: 500 ms before the opener.
    static constexpr unsigned control_slots = 2; // Of the client, besides the frame being sent.
    struct Message {
        wss::Kind kind{};
        std::uint32_t turn{}, stream{};
        std::uint64_t detected_us{};
        std::string text;
    };

    using Opener = std::variant<session::Start, session::Wake>;
    struct Wish {
        Opener opener;
        std::uint64_t mark{};  // Where speech starts, on the capture clock.
        bool detected = false; // By a detector.
        bool stops = false;    // The same press has stopped a reply.
    };

    // wss::Session
    bool random(std::uint8_t *out, std::size_t length) noexcept override;
    wss::Bytes bearer() noexcept override { return config_.bearer; }
    void handshake_power(bool) noexcept override {}
    wss::Bytes hello() noexcept override;
    wss::Decision before_hello(wss::Bytes bytes) noexcept override;
    void turn_open(wss::Time socket, std::uint32_t turn, wss::OpenResult result) noexcept override;
    void stream_open(wss::Time socket, std::uint32_t turn, std::uint32_t stream,
                     wss::OpenResult result) noexcept override;
    void written(wss::Time socket, wss::Kind kind, std::uint32_t turn,
                 wss::Time completed) noexcept override;
    wss::Decision message(bool binary, wss::Bytes bytes) noexcept override;
    bool overtakes(wss::Bytes text) noexcept override;
    // session::Speaker
    session::Count mute(session::Tag output, session::Count reported) noexcept override;

    std::uint64_t now() const noexcept { return clock_.now().us; }
    void note(const char *name, std::uint32_t turn = 0, std::uint32_t stream = 0,
              std::int64_t value = 0) noexcept;
    void note_level(std::uint32_t turn, std::uint32_t stream) noexcept;
    wss::Decision negotiate(bool binary, wss::Bytes bytes) noexcept;
    wss::Decision confirm(const wire::Event &event, const wire::Ack &ack) noexcept;
    wire::Context context() const noexcept { return {config_.board, sid_, &caps_}; }
    static wss::Decision terminal(const wire::Event &event) noexcept;
    static wss::Decision refuse(std::uint32_t code, bool profile = false) noexcept;
    void control(wss::Bytes bytes, std::uint64_t at) noexcept;
    void reject(session::Tag tag, wire::Status status, std::uint64_t at) noexcept;
    void media_end(const wire::Event &event, std::uint64_t at) noexcept;
    void packet(wss::Bytes bytes, std::uint64_t at) noexcept;
    bool waits(wss::Bytes bytes) noexcept;
    void relieve() noexcept;

    session::Result step(const session::Input &input, std::uint64_t detected_us,
                         const wire::Event *event = nullptr) noexcept;
    session::Result step(const session::Input &input) noexcept { return step(input, now()); }
    void apply(const session::Action &action, const wire::Event *event) noexcept;
    void apply_open(const session::Action &action) noexcept;
    void apply_upload(const session::Action &action) noexcept;
    void apply_stop(const session::Action &action) noexcept;
    void apply_withdraw(const session::Action &action) noexcept;
    void apply_reply(const session::Action &action, const wire::Event *event) noexcept;
    void apply_control(const session::Action &action) noexcept;
    void ended() noexcept;
    void mark(diag::Event event) noexcept { marker_.mark(event, clock_.now()); }
    void begin_marks(diag::Origin origin) noexcept;
    bool give_up(session::Cause cause) noexcept;
    bool interrupt() noexcept;
    void abort_turn(session::Cause cause, std::uint64_t detected_us) noexcept;

    void send(wss::Kind kind, const wire::Event &event) noexcept;
    void send(wss::Kind kind, session::Tag tag, const session::Detail &detail) noexcept;
    void flush() noexcept;
    bool submit(const Message &item) noexcept;
    void purge(std::uint32_t turn, bool upload_only) noexcept;
    void watch_transport() noexcept;
    void retry_refused() noexcept;
    void listen_on(std::uint64_t detected_us) noexcept;
    void lose(std::uint64_t detected_us) noexcept;
    void settle_abort() noexcept;
    bool offer(const Wish &wish) noexcept;
    bool confirms(std::uint64_t held_us) const noexcept;
    void offer_wanted() noexcept;
    void playback() noexcept;
    void open_capture() noexcept;
    void capture() noexcept;
    void take_call(const wire::Event *event) noexcept;
    void serve_tools() noexcept;
    bool writable() const noexcept;

    const hal::MonotonicClock &clock_;
    Voice &voice_;
    Observer &observer_;
    Marker marker_;
    tools::Registry *const tools_;
    const Config config_;
    const Random random_;
    Line line_;
    wss::Client client_;
    session::Turn turn_{*this};
    wire::Codec codec_;
    wire::Streams streams_{wire::Sender::device};
    Counts counts_;

    // Negotiation. The names in caps_ point at the literals of the offer.
    wire::Hello offer_;
    std::string text_ = std::string(wire::text_limit, '\0');
    std::string sid_, previous_sid_;
    std::uint32_t previous_turn_ = 0;
    wire::Names caps_;

    // One message or intent.
    std::uint64_t detected_us_ = 0;
    std::optional<session::Cause> fault_;
    std::optional<wire::Status> violation_;
    std::optional<session::Tag> advice_; // To listen on.
    std::uint64_t advice_due_us_ = 0;
    std::optional<std::uint32_t> close_;
    bool receive_ = false;
    std::optional<std::uint64_t> full_since_us_; // First hold since the pool was relieved.
    std::uint64_t room_us_ = 0, polled_us_ = 0;  // How long it has had room, and the last look.
    wss::Decision decision_;

    std::optional<Wish> wanted_; // A start that waits for the last turn to settle.
    bool announced_ = false;     // The session knows the tools.
    bool detected_ = false;      // Of the wake that is being sent.
    bool resuming_ = false;      // The latest start came from advice, not from the user.
    bool stopped_ = false;       // Or from the press that stopped a reply.
    bool doubtful_ = false;      // Or from a detector alone, at this time.
    std::uint64_t phrase_us_ = 0;
    std::deque<Message> outbox_;
    session::Tag cancel_tag_, cancelled_tag_;
    bool blocked_ = false;
    bool queued_ = false; // The client has work that it has not polled yet.
    bool abort_ = false;
    std::uint64_t abort_us_ = 0;

    Upload packet_;
    std::optional<std::uint32_t> opening_; // An open capture that the turn has not taken yet.
    bool limit_ = false;
    session::Limits limits_;
    std::uint32_t sounded_ = 0;   // The last reply stream that was heard.
    std::uint32_t cancelled_ = 0; // The last turn that the robot cancelled.
    std::optional<std::uint64_t> stopping_us_;
    std::uint32_t way_ = 0;                   // As followed last.
    std::optional<std::uint64_t> refused_us_; // The token, by the latest attempt.
    bool retrying_ = false;                   // An attempt after that has no result yet.
    std::uint32_t packets_sent_ = 0;          // Before the live capture.
};

} // namespace mikrobi::app

#endif
