#ifndef MIKROBI_HOST_PLATFORM_TLS_NETWORK_HPP
#define MIKROBI_HOST_PLATFORM_TLS_NETWORK_HPP

#include <memory>
#include <string>
#include <vector>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/network.hpp"
#include "mikrobi/hal/wall_clock.hpp"
#include "operation_queue.hpp"
#include "tls_stream.hpp"

namespace mikrobi::host {

// Where a TLS host name connects to. The composition resolves names before the robot starts,
// because getaddrinfo blocks. The certificate is always checked against `host`.
struct PeerAddress {
    std::string host;
    std::string numeric_address;
};

// hal::Network over nonblocking sockets. There are no threads: all progress happens in poll, which
// never waits for the peer but does the TLS computations itself, and in the optional wait below.
// The buffers of pending work are touched only inside poll, so cancel and abort return them at the
// next poll.
//
// - A send reports the accepted prefix, at most one 4 KiB record. A receive reports what arrived.
// - A send that expires with part of its record on the wire breaks the stream. A transfer that
//   completes at or after its deadline times out, reports its bytes and keeps the stream.
// - send and receive are rejected with `disconnected` unless their generation's stream is open.
// - An abort in a newer generation has to cover the stream that exists, see Admission::strands.
// - connect is rejected with `busy` until the older stream is closed and all of its callbacks have
//   returned, and `unsupported` without trust anchors.
// - Peer loss is noticed by pending or later transfers. Failures to reach the peer are io_error.
class TlsNetwork final : public hal::Network {
  public:
    static constexpr std::size_t send_capacity = 4;
    static constexpr std::size_t receive_capacity = 2;

    // Pool and clocks must outlive the port.
    TlsNetwork(std::unique_ptr<TlsTrust> trust, std::vector<PeerAddress> peers, BufferPool &pool,
               const hal::MonotonicClock &clock, const hal::WallClock &wall_clock);

    hal::Status connect(hal::Request request, const hal::TlsEndpoint &endpoint,
                        hal::Receiver<hal::ConnectResult> receiver) noexcept override;
    hal::Status send(hal::Request request, hal::Buffer input,
                     hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status receive(hal::Request request, hal::Buffer output,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    hal::Status abort(hal::Request request, hal::Generation through,
                      hal::Receiver<hal::Completion> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

    // Host pacing between polls: block until the socket can make progress or the timeout passes.
    // Returns at once if poll has not seen the latest submission or cancellation yet.
    void wait(int timeout_ms) const noexcept;

  private:
    enum class Phase : std::uint8_t { idle, resolving, connecting, handshaking, open };
    struct Nothing {};
    using Connects = OperationQueue<hal::ConnectResult, hal::TlsEndpoint>;
    using Transfers = OperationQueue<hal::BufferCompletion, Nothing>;
    using Aborts = OperationQueue<hal::Completion, Nothing>;

    hal::Status transfer(Transfers &queue, const hal::Request &request, hal::Buffer buffer,
                         hal::Receiver<hal::BufferCompletion> receiver) noexcept;
    void expire(hal::MonotonicTime now) noexcept;
    void advance_connect(Connects::Entry &entry) noexcept;
    hal::Status start_connect(const hal::TlsEndpoint &endpoint) noexcept;
    hal::Status start_handshake(const hal::TlsEndpoint &endpoint) noexcept;
    template <typename Step>
    void advance_transfers(Transfers &queue, short &interest, Step step) noexcept;
    void close() noexcept;
    void break_stream(hal::Status status, hal::MonotonicTime now) noexcept;

    std::unique_ptr<TlsTrust> trust_;
    std::vector<PeerAddress> peers_;
    const hal::MonotonicClock &clock_;
    const hal::WallClock &wall_clock_;
    Admission admission_;
    Connects connects_;
    Transfers sends_;
    Transfers receives_;
    Aborts aborts_;

    Phase phase_ = Phase::idle;
    std::uint64_t generation_ = 0;      // Of the latest connect.
    UniqueFd socket_;                   // While connecting. The stream owns it afterwards.
    std::unique_ptr<TlsStream> stream_; // From handshaking on.
    short connect_interest_ = 0;        // poll(2) events that unblock each kind of work.
    short send_interest_ = 0;
    short receive_interest_ = 0;
    bool unseen_work_ = false;
};

} // namespace mikrobi::host

#endif
