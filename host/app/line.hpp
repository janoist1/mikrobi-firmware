#ifndef MIKROBI_HOST_APP_LINE_HPP
#define MIKROBI_HOST_APP_LINE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/network.hpp"

namespace mikrobi::app {

// The turn owner needs two facts that the socket client keeps to itself: when bytes were observed
// and when the last byte of a cancel or cancelled left. This decorator sits between the client and
// the network port, stamps both and mirrors the client's bounded writer queue.
//
// The mirror relies on the client's documented order: one writer, first in, first out, with
// withdraw as the only exception. Every frame is checked against the mirror by opcode and size.
// A mismatch sets broken(), and the owner has to end the transport.
class Line final : public hal::Network {
  public:
    enum class Kind : std::uint8_t { control, upload, media, cancel, cancelled };
    struct Message {
        Kind kind{};
        std::uint32_t turn{};
        std::size_t bytes{}; // Payload without the WebSocket header.
    };
    struct Written {
        Kind kind{};
        std::uint64_t at_us{};
        std::uint64_t order{}; // Position among all completions, see heard_order.
    };

    // `out` is the client's transmit slot. It is read at submission only, before the loan.
    Line(hal::Network &port, const hal::MonotonicClock &clock, const std::uint8_t *out) noexcept
        : port_(port), clock_(clock), out_(out) {}

    // Call after the client accepted a message.
    void expect(Message message) noexcept;
    // Mirror the client's purge. A message with bytes on the wire stays.
    void withdraw(std::uint32_t turn, bool upload_only) noexcept;
    // The oldest completed cancel or cancelled that was delivered before `order`.
    std::optional<Written> take_written(std::uint64_t order = UINT64_MAX) noexcept;

    unsigned media() const noexcept { return count(true); }
    unsigned controls() const noexcept { return count(false); }
    // The latest receive completion. The client hands out its messages before the next one.
    std::uint64_t heard_us() const noexcept { return heard_us_; }
    std::uint64_t heard_order() const noexcept { return heard_order_; }
    bool broken() const noexcept { return broken_; }

    hal::Status connect(hal::Request request, const hal::TlsEndpoint &endpoint,
                        hal::Receiver<hal::ConnectResult> receiver) noexcept override;
    hal::Status send(hal::Request request, hal::Buffer input,
                     hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status receive(hal::Request request, hal::Buffer output,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status abort(hal::Request request, hal::Generation through,
                      hal::Receiver<hal::Completion> receiver) noexcept override;
    void poll() noexcept override { port_.poll(); }
    void cancel(hal::Generation through) noexcept override;

  private:
    unsigned count(bool packets) const noexcept;
    void begin(std::uint32_t bytes) noexcept;
    void sent(const hal::BufferCompletion &event) noexcept;
    void reset() noexcept;
    void drop(std::size_t index) noexcept;

    hal::Network &port_;
    const hal::MonotonicClock &clock_;
    const std::uint8_t *const out_;
    hal::Receiver<hal::BufferCompletion> sending_{};
    hal::Receiver<hal::BufferCompletion> receiving_{};
    std::uint64_t retired_ = 0;
    std::uint64_t heard_us_ = 0;
    std::uint64_t heard_order_ = 0;
    std::uint64_t order_ = 0;
    std::array<Message, 8> queue_{};
    std::size_t size_ = 0;
    std::array<Written, 2> written_{};
    std::size_t done_ = 0;
    std::uint32_t left_ = 0; // Unsent bytes of the frame on the wire, zero between frames.
    bool tracked_ = false;   // That frame is queue_[0].
    bool committed_ = false; // Some of its bytes were taken.
    bool broken_ = false;
};

} // namespace mikrobi::app

#endif
