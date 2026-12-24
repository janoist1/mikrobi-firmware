#ifndef MIKROBI_UPDATE_HTTP_GET_HPP
#define MIKROBI_UPDATE_HTTP_GET_HPP

#include <array>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/network.hpp"
#include "mikrobi/update/fetch.hpp"

namespace mikrobi::update {

// Fetch over the TLS port that also carries the voice, so the same certificate, clock and policy
// hold. It needs a port of its own, because it counts the generations of the connection, and two
// buffers of that port. HTTP/1.1 with one connection per request: a redirect, a chunked or
// compressed body and a missing length fail.
class HttpGet final : public Fetch {
  public:
    static constexpr std::size_t request_bytes = 2048; // The least size of the send buffer.
    static constexpr std::uint64_t connect_us = 10'000'000;
    static constexpr std::uint64_t stall_us = 10'000'000; // H1.

    struct Slot {
        hal::Buffer buffer;
        std::uint8_t *data{};
    };
    // `bearer` is the token of the robot. It lives as long as this and never goes into a log.
    HttpGet(hal::Network &network, const hal::MonotonicClock &clock,
            const hal::TlsEndpoint &endpoint, std::string_view bearer, Slot send,
            Slot receive) noexcept;
    HttpGet(const HttpGet &) = delete;
    HttpGet &operator=(const HttpGet &) = delete;

    void open(std::string_view path, const Limits &limits) noexcept override;
    Got poll(std::uint8_t *output, std::size_t capacity) noexcept override;
    const Reply &reply() const noexcept override { return reply_; }
    void close() noexcept override;
    bool closed() const noexcept override { return !live_ && !draining() && !waiting_; }

  private:
    enum class Part : std::uint8_t { connecting, sending, head, body, done, broken };
    struct Pending {
        bool busy{}, done{};
        hal::Status status{};
        std::uint32_t bytes{};
    };

    bool draining() const noexcept { return work_.busy || fence_.busy; }
    void connect() noexcept;
    void advance() noexcept;
    void send() noexcept;
    void receive() noexcept;
    void take_head() noexcept;
    Got give(std::uint8_t *output, std::size_t capacity) noexcept;
    void hang_up() noexcept;
    hal::Request request(std::uint64_t limit_us) noexcept;
    hal::Receiver<hal::BufferCompletion> transfer() noexcept;
    std::size_t write_request() noexcept;

    hal::Network &network_;
    const hal::MonotonicClock &clock_;
    const hal::TlsEndpoint endpoint_;
    const std::string_view bearer_;
    const Slot send_, receive_;

    std::array<char, 128> path_{};
    std::size_t path_size_ = 0;
    Limits limits_{};
    std::uint64_t due_us_ = 0;
    bool waiting_ = false; // Asked for, and the connection before it is still closing.
    bool live_ = false;    // There is a connection.
    Part part_ = Part::done;
    Reply reply_{};
    std::array<char, 2048> head_{};
    std::size_t head_size_ = 0;
    std::uint32_t left_ = 0;          // Of the body.
    std::size_t sent_ = 0, size_ = 0; // Of the request.
    std::size_t from_ = 0, to_ = 0;   // Bytes of the body in the receive buffer.
    std::uint64_t generation_ = 0, sequence_ = 0;
    Pending work_{}, fence_{}; // One call at a time, and the end of the connection beside it.
};

// Status and headers up to the blank line. False if this client cannot take the body as it is.
bool parse_head(std::string_view head, Fetch::Reply &reply) noexcept;

} // namespace mikrobi::update

#endif
