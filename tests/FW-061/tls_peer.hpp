#ifndef MIKROBI_TESTS_FW061_TLS_PEER_HPP
#define MIKROBI_TESTS_FW061_TLS_PEER_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mikrobi::test {

struct Validity {
    std::string from = "20260101000000";
    std::string to = "20270101000000";
};

// A certificate authority with one server certificate, generated in memory from a fixed seed.
class TestPki {
  public:
    explicit TestPki(std::uint32_t seed, const std::string &host = "robot.test",
                     const Validity &server = {}, const Validity &authority = {});
    ~TestPki();
    TestPki(const TestPki &) = delete;
    TestPki &operator=(const TestPki &) = delete;

    std::vector<std::uint8_t> authority_der() const;

  private:
    friend class TlsPeer;
    struct State;
    std::unique_ptr<State> state_;
};

// A TLS server on a loopback port, driven step by step by the test. It serves one connection at a
// time and never blocks. The PKI must outlive it.
class TlsPeer {
  public:
    explicit TlsPeer(TestPki &pki);
    ~TlsPeer();
    TlsPeer(const TlsPeer &) = delete;
    TlsPeer &operator=(const TlsPeer &) = delete;

    std::uint16_t port() const noexcept;
    void step();

    bool silent = false;  // Accept the connection but never answer the handshake.
    bool reading = true;  // Stop reading to block the client's sends.
    std::string outgoing; // Sent as soon as the connection is up.
    std::string received;
    bool lost = false; // The client's side ended the connection.

    int accepted() const noexcept;
    bool established() const noexcept;
    void hang_up(); // Orderly TLS and TCP close.

  private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace mikrobi::test

#endif
