#include "tls_network.hpp"

#include <sys/poll.h>

#include <algorithm>

#include "tcp_socket.hpp"

namespace mikrobi::host {

using hal::Status;

namespace {

bool valid_endpoint(const hal::TlsEndpoint &endpoint) noexcept {
    const auto end = std::find(endpoint.host.begin(), endpoint.host.end(), '\0');
    return endpoint.port != 0 && end != endpoint.host.begin() && end != endpoint.host.end() &&
           std::all_of(endpoint.host.begin(), end, [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '-' || c == '.';
           });
}

bool waiting(TlsProgress progress) noexcept {
    return progress == TlsProgress::want_read || progress == TlsProgress::want_write;
}

short interest_of(TlsProgress progress) noexcept {
    return progress == TlsProgress::want_write ? POLLOUT : POLLIN;
}

Status failure_of(TlsProgress progress) noexcept {
    switch (progress) {
    case TlsProgress::closed:
        return Status::disconnected;
    case TlsProgress::untrusted:
        return Status::verification_failed;
    case TlsProgress::clock_unknown:
        return Status::clock_unknown;
    default:
        return Status::io_error;
    }
}

} // namespace

TlsNetwork::TlsNetwork(std::unique_ptr<TlsTrust> trust, std::vector<PeerAddress> peers,
                       BufferPool &pool, const hal::MonotonicClock &clock,
                       const hal::WallClock &wall_clock)
    : trust_(std::move(trust)), peers_(std::move(peers)), clock_(clock), wall_clock_(wall_clock),
      connects_(admission_, nullptr, 1), sends_(admission_, &pool, send_capacity),
      receives_(admission_, &pool, receive_capacity), aborts_(admission_, nullptr, 1) {}

Status TlsNetwork::connect(hal::Request request, const hal::TlsEndpoint &endpoint,
                           hal::Receiver<hal::ConnectResult> receiver) noexcept {
    if (!trust_) {
        return Status::unsupported;
    }
    const auto now = clock_.now();
    if (const auto admitted = admission_.check(request, now); admitted != Status::ok) {
        return admitted;
    }
    const auto generation = request.operation.generation.value;
    if (!valid_endpoint(endpoint) || generation <= generation_) {
        return Status::invalid; // One connect per generation, even after a failure.
    }
    // An older connect that still has to return fills its queue of one, which is busy as well.
    const hal::Generation older{generation - 1};
    if (phase_ != Phase::idle || !sends_.drained(older) || !receives_.drained(older)) {
        return Status::busy;
    }
    const auto status = connects_.submit(request, receiver, {}, endpoint, now);
    if (status == Status::ok) {
        generation_ = generation;
        phase_ = Phase::resolving;
        unseen_work_ = true;
    }
    return status;
}

Status TlsNetwork::transfer(Transfers &queue, const hal::Request &request, hal::Buffer buffer,
                            hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    const auto now = clock_.now();
    if (const auto admitted = admission_.check(request, now); admitted != Status::ok) {
        return admitted;
    }
    if (phase_ != Phase::open || request.operation.generation.value != generation_) {
        return Status::disconnected;
    }
    const auto status = queue.submit(request, receiver, buffer, {}, now);
    unseen_work_ = unseen_work_ || status == Status::ok;
    return status;
}

Status TlsNetwork::send(hal::Request request, hal::Buffer input,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    return transfer(sends_, request, input, receiver);
}

Status TlsNetwork::receive(hal::Request request, hal::Buffer output,
                           hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    return transfer(receives_, request, output, receiver);
}

Status TlsNetwork::abort(hal::Request request, hal::Generation through,
                         hal::Receiver<hal::Completion> receiver) noexcept {
    if (through.value == 0 || request.operation.generation.value <= through.value) {
        return Status::invalid;
    }
    const auto now = clock_.now();
    const auto admitted = admission_.check(request, now);
    const auto live = phase_ == Phase::idle ? 0 : generation_;
    if (admitted == Status::ok && Admission::strands(request.operation, live, through)) {
        return Status::invalid;
    }
    const auto status = aborts_.submit(request, receiver, {}, {}, now);
    if (status == Status::ok) {
        cancel(through);
    }
    return status;
}

void TlsNetwork::cancel(hal::Generation through) noexcept {
    const auto now = clock_.now();
    admission_.retire(through);
    if (phase_ != Phase::idle && generation_ <= through.value) {
        close();
    }
    connects_.cancel(through, now);
    sends_.cancel(through, now);
    receives_.cancel(through, now);
    aborts_.cancel(through, now);
    unseen_work_ = true;
}

void TlsNetwork::poll() noexcept {
    unseen_work_ = false;
    expire(clock_.now());
    if (auto *entry = connects_.pending()) {
        advance_connect(*entry);
    }
    // Receive first, so that data which arrived before a disconnect is not lost to a failed send.
    advance_transfers(receives_, receive_interest_, [this](const Transfers::Entry &entry) {
        return stream_->read(receives_.data(entry), entry.buffer.bytes);
    });
    advance_transfers(sends_, send_interest_, [this](const Transfers::Entry &entry) {
        return stream_->write(sends_.data(entry), entry.buffer.bytes);
    });
    connects_.dispatch();
    receives_.dispatch();
    sends_.dispatch();
    // Accepting an abort already closed the stream if it covers it. The abort is complete once the
    // affected callbacks, which can take a while, have returned.
    aborts_.finish_if([](const auto &) { return true; }, Status::ok, clock_.now());
    aborts_.dispatch();
}

void TlsNetwork::expire(hal::MonotonicTime now) noexcept {
    const auto *connecting = connects_.pending();
    const auto *sending = sends_.pending(); // Only the oldest send can have bytes on the wire.
    const auto broken = (connecting != nullptr && connecting->request.deadline.expired(now)) ||
                        (sending != nullptr && sending->request.deadline.expired(now) &&
                         stream_->write_in_flight());
    connects_.expire(now);
    sends_.expire(now);
    receives_.expire(now);
    if (broken) {
        break_stream(Status::disconnected, now);
    }
}

void TlsNetwork::advance_connect(Connects::Entry &entry) noexcept {
    auto status = Status::ok;
    if (phase_ == Phase::resolving) {
        status = start_connect(entry.work);
    }
    if (status == Status::ok && phase_ == Phase::connecting) {
        status = start_handshake(entry.work);
    }
    if (status == Status::ok && phase_ == Phase::handshaking) {
        const auto progress = stream_->handshake();
        if (progress == TlsProgress::done) {
            // The handshake computes for a while, so observe its result with a fresh time.
            const auto now = clock_.now();
            connects_.finish(entry, Status::ok, now, {{}, hal::TlsResumption::full});
            phase_ = Phase::open;
            if (entry.request.deadline.expired(now)) {
                close();
            }
            return;
        }
        connect_interest_ = interest_of(progress);
        status = waiting(progress) ? Status::ok : failure_of(progress);
    }
    if (status != Status::ok) {
        break_stream(status, clock_.now());
    }
}

Status TlsNetwork::start_connect(const hal::TlsEndpoint &endpoint) noexcept {
    // Without trustworthy time the handshake cannot succeed, so leave the peer alone.
    hal::WallTime utc{};
    if (const auto status = wall_clock_.read(utc); status != Status::ok) {
        return status;
    }
    const auto peer = std::find_if(peers_.begin(), peers_.end(), [&endpoint](const auto &known) {
        return known.host == endpoint.host.data();
    });
    if (peer == peers_.end()) {
        return Status::io_error;
    }
    socket_ = tcp_connect(peer->numeric_address, endpoint.port);
    phase_ = Phase::connecting;
    connect_interest_ = POLLOUT;
    return socket_ ? Status::ok : Status::io_error;
}

Status TlsNetwork::start_handshake(const hal::TlsEndpoint &endpoint) noexcept {
    const auto state = tcp_connect_state(socket_.get());
    if (state != TcpState::connected) {
        return state == TcpState::pending ? Status::ok : Status::io_error;
    }
    stream_ = TlsStream::open(*trust_, std::move(socket_), endpoint.host.data(), wall_clock_);
    phase_ = Phase::handshaking;
    return stream_ ? Status::ok : Status::io_error;
}

// Each transfer takes time, so look for expired work before every one. That can also break the
// stream, which leaves nothing pending.
template <typename Step>
void TlsNetwork::advance_transfers(Transfers &queue, short &interest, Step step) noexcept {
    interest = 0;
    for (;;) {
        expire(clock_.now());
        auto *entry = queue.pending();
        if (entry == nullptr) {
            return;
        }
        const TlsTransfer result = step(*entry);
        if (waiting(result.progress)) {
            interest = interest_of(result.progress);
            return;
        }
        if (result.progress != TlsProgress::done) {
            break_stream(failure_of(result.progress), clock_.now());
            return;
        }
        hal::BufferCompletion event{};
        event.bytes = result.bytes;
        entry->progress = result.bytes; // A late completion still reports what moved.
        queue.finish(*entry, Status::ok, clock_.now(), event);
    }
}

void TlsNetwork::close() noexcept {
    stream_.reset();
    socket_.reset();
    phase_ = Phase::idle;
}

// Transfers are admitted only for the open stream, so all pending work belongs to it.
void TlsNetwork::break_stream(Status status, hal::MonotonicTime now) noexcept {
    close();
    const auto all = [](const auto &) { return true; };
    connects_.finish_if(all, status, now);
    sends_.finish_if(all, status, now);
    receives_.finish_if(all, status, now);
}

void TlsNetwork::wait(int timeout_ms) const noexcept {
    if (unseen_work_) {
        return;
    }
    if (phase_ == Phase::connecting || phase_ == Phase::handshaking) {
        const auto fd = stream_ ? stream_->socket() : socket_.get();
        tcp_wait(fd, connect_interest_, timeout_ms);
        return;
    }
    // Without pending work there is nothing to wake up for: poll(2) ignores descriptor -1.
    const auto events = static_cast<short>(send_interest_ | receive_interest_);
    tcp_wait(stream_ && events != 0 ? stream_->socket() : -1, events, timeout_ms);
}

} // namespace mikrobi::host
