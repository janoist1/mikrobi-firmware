# Portable core and HAL

**Revision** `hal-v1.0`, frozen at the W0 boundary together with the source list in
`components/portable_sources.txt`.

Port signatures, ownership, cancellation and timing rules, the dependency direction and
the source list change only through the contract-change task of the
[quality rules](QUALITY.md): affected owners, revised interfaces and failure vectors, a
compatibility decision, a new revision here and an undo procedure. The contract cases of
`tests/FW-058` and `tests/FW-061` change with it. A task card that already names its new
component extends the list by registering that component below. It may add only the new
sources and the new component's own dependency edges towards the contract and HAL layers.

FW-058 defines the boundary between the portable C++17 core and host or ESP-IDF
adapters. The composition supplies the port instances, clocks and pool storage
before work starts. Platform headers, handles and worker primitives stay in
adapters. The HAL has no wire schema changes.

| Port | Data and clock | Terminal event or result |
|---|---|---|
| Audio capture | Slot filled with mono PCM16, generation-local sample position and requested rate | Actual first sample and frame count, or no usable PCM |
| Audio playback | Read-only mono PCM16 block at a caller-supplied sample position and rate | Rendered prefix at the device stream boundary, including partial progress |
| Display | Read-only, strided RGB565 rectangle, monotonic deadline | Strip transfer result and slot return. FW-024 owns dimming policy. |
| Buttons | Debounced edges, local monotonic timestamps | Next press or release, or input failure |
| Network | One validated TLS stream per connection generation, monotonic deadlines | Confirmed full/resumed handshake or unknown, send/receive progress, or asynchronous abort fence |
| Storage | Keyed atomic records and a composition-authorized inactive flash range, monotonic deadlines | Record publication or read, flash progress or erase result |
| Monotonic clock | Instance-local microseconds, including sleep | Infallible, nondecreasing snapshot |
| Wall clock | Trustworthy UTC microseconds since the Unix epoch, may jump | UTC snapshot or `clock_unknown` |
| BLE central | Legacy advertisement scan, generation-bound GATT link, monotonic deadlines | Scan, link, GATT events, or disconnect fence after teardown and buffer return |
| Camera | One RGB565 frame in a caller slot, monotonic capture time | Geometry and frame bytes or capture failure |
| Power | Supply measurement or authorized power transition, monotonic deadlines | Timestamped supply state or transition result |
| Wake inference | Read-only consecutive mono PCM16, generation-local sample clock | Decision through the end of the block, with detector `none`, `model_a` or `model_b` |

A board without a camera or BLE gets the ports of `mikrobi/hal/absent.hpp`, which refuse every
submission with `unavailable`. The capability list of its [profile](../profiles/boards/) decides.

## Scheduling and ownership

- The component that owns a port calls its methods serially in one owner
  context. The adapter may use fixed-capacity driver queues. Driver workers
  and ISRs publish internal events. Only the owner's bounded `poll()`
  dispatches callbacks. A callback performs bounded work and must avoid
  re-entering its port. The owner keeps the callback context alive until drain.
- Submission returns `ok` when accepted. A port immediately rejects work it
  cannot admit. On rejection the caller keeps the slot and receives no event.
  A buffer is a provisioned pool/slot pair with a bounded byte extent. A
  successful submission exclusively loans the slot to the port. The caller
  can touch and reuse it from the terminal callback onward.
- Each accepted operation produces exactly one terminal callback. Status and
  byte or sample counts describe device progress as defined by each port.
  Adapters queue a terminal callback only after relinquishing access to its
  slot. A storage publication, transport write or visible frame can have
  effects before callback delivery. Check each port for partial progress and
  recovery rules. Capture and playback return terminal
  events in submission order.
- A port's accepted generations advance monotonically. Sequence numbers
  advance within each generation. Start both at one and never wrap. Before
  exhausting an ID domain, drain and recreate the port and its dispatch
  context. The original generation and sequence travel with every completion,
  independent of pool slot reuse. A generation-scoped link uses one generation
  for its I/O lifetime.
- `cancel(generation)` fences that generation and older generations immediately,
  and repeated cancellation is safe. Cancelled or expired work retains its
  loan until the adapter has stopped touching the buffer. A terminal outcome
  fixed before cancel remains fixed. For pending work the monotonic deadline
  is due at equality. A completion observed at or after the deadline times out.
  Keep polling until all accepted work has returned before teardown.
- A network abort or BLE disconnect in a newer generation than the live link
  must cover that link. When its `through` generation is older, the port
  returns `invalid` and changes nothing. In the live link's own generation, a
  fence for older generations retires only those and leaves the link alone.
  While an older link is live or draining, a BLE scan or a connect on either
  port in a newer generation returns `busy`.
- Discard duplicate or obsolete hardware notifications by operation ID in the
  adapter. At the application boundary, reclaim each returned slot, then
  discard stale application effects by generation. Reusing the slot does not
  reuse the operation ID.

Audio positions and durations count samples on a directional, generation-local
clock. The type helpers check underflow and overflow and preserve the output
on error. Extend wrapping 32-bit device counters only when the interval is
known to be shorter than half a cycle. Device reset starts a new stream. Wall
clock jumps affect neither sample positions nor deadline arithmetic.

Contract macros check programming errors. Validate untrusted input with
ordinary status-producing code. Host debug and sanitizer presets enable
contracts. Unsanitized release type-checks the expressions without evaluating
them. Checks must be pure. The default failure handler aborts. Tests may
install a recording handler with all checkers quiescent and must stop invalid
operations when that handler returns.

## Register a portable component

1. Place public headers under `include/` and portable translation units inside
   the component's leaf directory. A leaf may be nested under `components/`.
2. Add a leaf `CMakeLists.txt` containing
   `mikrobi_component(NAME <name> SOURCES <relative paths> DEPENDS <names>)`.
   Use a unique valid CMake target name and paths relative to the leaf.
   Leave `SOURCES` empty for a header-only component. The host discovers the
   leaves recursively and rejects any mismatch against `components/portable_sources.txt`.
   The target build runs the same registration and check through `tools/build/CMakeLists.txt`.
3. Register the source paths in `components/portable_sources.txt` and direct
   portable dependency edges in `docs/quality/host.toml`. Use the host
   test inventory for new required cases.
4. Run all three host presets through `tools/ci.sh`. Keep the same portable
   translation-unit inventory for target builds. The FW-049 smoke library
   is a compatibility fixture registered in the host entry point.

The fake pool, stepped clock and audio ports under `tests/FW-058/fakes/` are
available to FW-050 and FW-061. The seeded ownership model drives the same
fake on each host preset.
