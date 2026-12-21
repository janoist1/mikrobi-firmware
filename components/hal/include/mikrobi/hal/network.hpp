#ifndef MIKROBI_HAL_NETWORK_HPP
#define MIKROBI_HAL_NETWORK_HPP

#include <array>

#include "mikrobi/hal/types.hpp"

namespace mikrobi::hal {

struct TlsEndpoint {
    // NUL-terminated DNS name, 253 characters maximum. Trust policy is bound at composition.
    std::array<char, 254> host{};
    std::uint16_t port{};
};

enum class TlsResumption : std::uint8_t { unknown, full, resumed };

struct ConnectResult {
    Completion result{};
    TlsResumption resumption = TlsResumption::unknown;
};

// One TLS byte stream bound to the generation of a successful connect. Connect succeeds
// only after certificate chain and hostname validation with trustworthy time. Report full or
// resumed only when the TLS adapter can confirm the handshake type. A ticket offer alone
// leaves the result unknown. Failed connections report unknown. Each send
// or receive can complete with a nonempty prefix on ok. A failed transfer can report a
// prefix; retry policy belongs to the caller. Sends/receives are ordered within direction.
// Buffers are read-only for send and mutable for receive. Deadlines are monotonic.
// Additional failures: disconnected (including EOF), verification_failed, clock_unknown,
// unsupported (TLS policy unavailable), io_error. A broken stream requires a new generation.
//
// Cancel through a generation aborts its stream and fences its I/O. Abort provides a
// completion fence using a new generation strictly greater than through. It retires the
// requested generations at acceptance, and succeeds once their stream is closed and all
// corresponding buffers have returned. Aborting an already closed stream succeeds.
// Follows AsyncPort context, ownership and cancellation for all requests, including abort.
class Network : public AsyncPort {
  public:
    virtual Status connect(Request request, const TlsEndpoint &endpoint,
                           Receiver<ConnectResult> receiver) noexcept = 0;
    virtual Status send(Request request, Buffer input,
                        Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status receive(Request request, Buffer output,
                           Receiver<BufferCompletion> receiver) noexcept = 0;
    virtual Status abort(Request request, Generation through,
                         Receiver<Completion> receiver) noexcept = 0;
};

} // namespace mikrobi::hal

#endif
