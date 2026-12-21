#ifndef MIKROBI_HOST_PLATFORM_TLS_STREAM_HPP
#define MIKROBI_HOST_PLATFORM_TLS_STREAM_HPP

#include <cstdint>
#include <memory>
#include <vector>

#include "mikrobi/hal/wall_clock.hpp"
#include "unique_fd.hpp"

namespace mikrobi::host {

// The TLS seam. No Mbed TLS type crosses this header, so another build can compile
// tls_stream.cpp against its own copy of the library. The classes are concrete on purpose: an
// injectable engine would be a way around certificate validation.

// Trust anchors and the random generator of one network port. Not shared between threads.
class TlsTrust {
  public:
    // One DER certificate per anchor. Null if the list is empty or any anchor fails to parse.
    static std::unique_ptr<TlsTrust>
    create(const std::vector<std::vector<std::uint8_t>> &der_anchors);
    ~TlsTrust();
    TlsTrust(const TlsTrust &) = delete;
    TlsTrust &operator=(const TlsTrust &) = delete;

  private:
    friend class TlsStream;
    struct State;
    TlsTrust();
    std::unique_ptr<State> state_;
};

enum class TlsProgress : std::uint8_t {
    done,
    want_read,
    want_write,
    closed,        // The peer ended or reset the connection.
    untrusted,     // The chain, host name or validity dates did not verify.
    clock_unknown, // There was no trustworthy time to verify the dates against.
    failed,        // Protocol or resource failure.
};

struct TlsTransfer {
    TlsProgress progress = TlsProgress::failed;
    std::uint32_t bytes = 0; // Nonzero exactly when done.
};

// One TLS 1.2 client connection over a connected nonblocking socket. Always a full handshake:
// resumption is not offered because it would skip the certificate checks. No application data
// moves before handshake returned done. Any progress other than done or want_* is final.
class TlsStream {
  public:
    // Null on resource failure. The trust object and the clock must outlive the stream. The clock
    // is read while the certificates are verified and again right before handshake returns done.
    static std::unique_ptr<TlsStream> open(TlsTrust &trust, UniqueFd socket, const char *host,
                                           const hal::WallClock &clock);
    ~TlsStream();
    TlsStream(const TlsStream &) = delete;
    TlsStream &operator=(const TlsStream &) = delete;

    TlsProgress handshake() noexcept;
    TlsTransfer read(std::uint8_t *output, std::uint32_t capacity) noexcept;
    // Sends at most one record. After want_* the caller either repeats the same call or drops
    // the stream, because part of the record may already be on the wire.
    TlsTransfer write(const std::uint8_t *input, std::uint32_t size) noexcept;
    bool write_in_flight() const noexcept;
    int socket() const noexcept;

  private:
    struct State;
    TlsStream();
    std::unique_ptr<State> state_;
};

} // namespace mikrobi::host

#endif
