#ifndef MIKROBI_TESTS_FW062_MEMORY_NETWORK_HPP
#define MIKROBI_TESTS_FW062_MEMORY_NETWORK_HPP

#include <algorithm>
#include <cstring>
#include <deque>
#include <string>
#include <utility>

#include "buffer_pool.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/hal/network.hpp"
#include "operation_queue.hpp"
#include "synthetic_server.hpp"

namespace mikrobi::test {

// hal::Network that ends in a SyntheticServer in the same thread and on the same clock.
class MemoryNetwork final : public hal::Network {
  public:
    MemoryNetwork(SyntheticServer &server, host::BufferPool &pool, const hal::MonotonicClock &clock)
        : server_(server), pool_(pool), clock_(clock) {}

    bool refuse = false;             // Fail the next connects.
    bool untrusted = false;          // The next connects find a wrong certificate.
    bool blocked = false;            // The peer takes no bytes.
    bool deaf = false;               // Our writes fail. What has landed can still be read.
    std::uint64_t down_us = 0;       // Latency on the way to the robot.
    bool stalled = false;            // Nothing arrives. All of it lands at once afterwards.
    std::uint32_t chunk = 1U << 20U; // Bytes per transfer.
    std::uint32_t unsent = 0;        // Of the frame on the wire, zero between frames.
    std::size_t waiting() const { return landed_.size(); } // Landed, but not read yet.
    int connects = 0;

    void lose() { broken_ = open_; }

    hal::Status connect(hal::Request request, const hal::TlsEndpoint &,
                        hal::Receiver<hal::ConnectResult> receiver) noexcept override {
        const auto status = connects_.submit(request, receiver, {}, {}, clock_.now());
        generation_ = request.operation.generation.value;
        ++connects;
        return status;
    }
    hal::Status send(hal::Request request, hal::Buffer input,
                     hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        return open_ ? sends_.submit(request, receiver, input, {}, clock_.now())
                     : hal::Status::disconnected;
    }
    hal::Status receive(hal::Request request, hal::Buffer output,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept override {
        return open_ ? receives_.submit(request, receiver, output, {}, clock_.now())
                     : hal::Status::disconnected;
    }
    hal::Status abort(hal::Request request, hal::Generation through,
                      hal::Receiver<hal::Completion> receiver) noexcept override {
        const auto status = aborts_.submit(request, receiver, {}, {}, clock_.now());
        if (status == hal::Status::ok) {
            cancel(through);
        }
        return status;
    }
    void cancel(hal::Generation through) noexcept override {
        admission_.retire(through);
        if (generation_ <= through.value) {
            close();
        }
        connects_.cancel(through, clock_.now());
        sends_.cancel(through, clock_.now());
        receives_.cancel(through, clock_.now());
    }

    void poll() noexcept override {
        const auto now = clock_.now();
        if (auto *entry = connects_.pending()) {
            const auto status = refuse      ? hal::Status::io_error
                                : untrusted ? hal::Status::verification_failed
                                            : hal::Status::ok;
            if (status == hal::Status::ok) {
                open_ = true;
                server_.connected();
            }
            connects_.finish(*entry, status, now, {{entry->request.operation, status}, {}});
        }
        if (deaf) {
            fail(sends_);
        }
        if (auto *entry = sends_.pending(); entry && !blocked && !broken_) {
            const auto bytes = std::min(chunk, entry->buffer.bytes);
            const auto *data = reinterpret_cast<const char *>(sends_.data(*entry));
            server_.receive({data, bytes}, now.us);
            unsent = entry->buffer.bytes - bytes;
            finish(sends_, *entry, hal::Status::ok, bytes);
        }
        if (open_) {
            server_.step(now.us);
        }
        if (!server_.output.empty()) {
            air_.emplace_back(now.us + down_us, std::exchange(server_.output, {}));
        }
        for (; !stalled && !air_.empty() && air_.front().first <= now.us; air_.pop_front()) {
            landed_ += air_.front().second;
        }
        if (auto *entry = receives_.pending(); entry && !landed_.empty() && !broken_) {
            const auto bytes =
                std::min({chunk, entry->buffer.bytes, static_cast<std::uint32_t>(landed_.size())});
            std::memcpy(receives_.data(*entry), landed_.data(), bytes);
            landed_.erase(0, bytes);
            finish(receives_, *entry, hal::Status::ok, bytes);
        }
        if (broken_ || (open_ && server_.closing && air_.empty() && landed_.empty())) {
            fail(sends_);
            fail(receives_);
        }
        if (auto *entry = aborts_.pending()) {
            aborts_.finish(*entry, hal::Status::ok, now,
                           {entry->request.operation, hal::Status::ok});
        }
        connects_.dispatch();
        sends_.dispatch();
        receives_.dispatch();
        aborts_.dispatch();
    }

  private:
    struct Nothing {};
    using Transfers = host::OperationQueue<hal::BufferCompletion, Nothing>;

    void finish(Transfers &queue, Transfers::Entry &entry, hal::Status status,
                std::uint32_t bytes) {
        queue.finish(entry, status, clock_.now(),
                     {{entry.request.operation, status}, entry.buffer.handle, bytes});
    }
    void fail(Transfers &queue) {
        if (auto *entry = queue.pending()) {
            finish(queue, *entry, hal::Status::disconnected, 0);
        }
    }
    void close() {
        if (open_) {
            server_.disconnected();
        }
        open_ = broken_ = false;
        air_.clear();
        landed_.clear();
    }

    SyntheticServer &server_;
    host::BufferPool &pool_;
    const hal::MonotonicClock &clock_;
    host::Admission admission_;
    host::OperationQueue<hal::ConnectResult, Nothing> connects_{admission_, nullptr, 1};
    Transfers sends_{admission_, &pool_, 1};
    Transfers receives_{admission_, &pool_, 1};
    host::OperationQueue<hal::Completion, Nothing> aborts_{admission_, nullptr, 1};
    std::uint64_t generation_ = 0;
    bool open_ = false;
    std::deque<std::pair<std::uint64_t, std::string>> air_; // Under way, by arrival time.
    std::string landed_;
    bool broken_ = false;
};

} // namespace mikrobi::test

#endif
