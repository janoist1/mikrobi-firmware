#ifndef MIKROBI_TESTS_FW062_SYNTHETIC_SERVER_HPP
#define MIKROBI_TESTS_FW062_SYNTHETIC_SERVER_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "mikrobi/wire/streams.hpp"

namespace mikrobi::test {

// What the server does with one turn. The last plan repeats.
struct TurnPlan {
    unsigned endpoint_after = 25;   // Upload packets before its endpoint, zero to wait for a stop.
    unsigned reply_samples = 12000; // 24 kHz. An incomplete last frame is padded.
    std::string next = "idle";
    unsigned end_after_ms = 0; // Between the last sound of the reply and the end of the turn.
    bool filler = false;       // A short filler stream before the answer.
    bool settles = true;       // Answer a cancel. Otherwise stay silent.
    unsigned cancel_after = 0; // Cancel the turn itself after this many reply packets.
    unsigned gap_after = 0;    // Skip a sequence number after this many reply packets.
    unsigned bad_after = 0;    // Send a packet of another duration after this many.
    bool bad_endpoint = false; // Claim packets that were never sent.
    bool stalls = false;       // Never reply.
    bool floods = false;       // Send the reply without any pacing.
    bool timeout = false;      // Its endpoint says that nobody spoke.
    std::string outcome{};     // End the turn with this outcome instead of a reply.
};

struct Plan {
    enum class Greeting : std::uint8_t {
        accept,
        silent,     // Take the connection and never answer.
        no_upgrade, // HTTP 401, or what `refusal` says.
        policy,     // Fatal errors instead of an acknowledgement.
        overload,
        broken,          // Cut off JSON.
        unknown_profile, // Acknowledge a duration that was not offered.
    };
    Greeting greeting = Greeting::accept;
    std::string refusal = "401 Unauthorized";
    unsigned up_ms = 20, down_ms = 20;
    bool answers_close = true; // Otherwise the connection stays up after a close.
    std::vector<TurnPlan> turns{TurnPlan{}};
};

// The server side of protocol v1 as bytes in and bytes out, for any transport and any clock. It
// checks everything the robot sends with the FW-018 rules of the server and lists violations.
class SyntheticServer {
  public:
    explicit SyntheticServer(Plan plan);
    ~SyntheticServer();
    SyntheticServer(const SyntheticServer &) = delete;
    SyntheticServer &operator=(const SyntheticServer &) = delete;

    void connected();    // A new transport, with an empty stream in both directions.
    void disconnected(); // Keeps the record that a later session may resume.
    void receive(std::string_view bytes, std::uint64_t now_us);
    void step(std::uint64_t now_us);
    // Bytes for the robot. The transport removes what it has delivered.
    std::string output;
    bool closing = false; // The close handshake is over, the transport should end.

    // What the robot did, in order, without times.
    std::vector<std::string> trace;
    std::vector<std::string> violations;
    std::vector<std::string> tools;   // As the robot offered them in this session.
    std::vector<std::string> results; // ID, status and data of each result.
    unsigned late_packets = 0;        // Upload packets of a stream that was over.
    std::uint64_t upload_digest() const;
    std::uint64_t upload_samples() const; // Decoded, over all turns.
    double upload_peak() const;           // Of the decoded speech, 0 to 1.
    unsigned sessions() const;
    unsigned settled() const; // Cancels of the robot that were acknowledged.
    unsigned masked_keys() const;

    Plan plan;
    void call(const std::string &id, const std::string &name, const std::string &args,
              std::uint32_t ttl_ms = 2000);
    void send_text(const std::string &text); // Raw, for malformed messages.

    void begin_silent_reply(); // Open a reply stream and send nothing on it.

    void cancel_turn(); // As a server that was superseded, whatever the phase.

  private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace mikrobi::test

#endif
