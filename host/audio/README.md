# Host audio · FW-059

Link `host_audio` and include `audio/wav.hpp`. Construct one `Pool` and clock
per simulated robot. Keep each endpoint, receiver context and pool alive
through drain. Call both ports serially from the owner. Each pool holds
eleven native mono PCM16 slots. Capture and stepped playback each accept
up to four loans. Live playback accepts up to seven.

## Headless pump

- Give `Wav` a pointer and length for a complete immutable synthetic file.
  Keep the bytes alive. Parsing and file loading happen before the pump.
  A zero rate signals rejection. The accepted format is RIFF/WAVE with a
  16-byte PCM format chunk, one or two channels, 16 bits and 16, 24, 44.1
  or 48 kHz. A stereo frame becomes the arithmetic mean of both channels.
  Each new generation rewinds the reader, including after cancel or EOF.
- Bind `Capture(pool, clock, wav)` and `Playback(pool, clock, sink)` with a
  `NumericSink(48000)` or another supported rate. The only WAV writer lives
  in the synthetic tests. Its disposable file stays in memory.
- Submit 320-byte capture slots at 16 kHz and contiguous playback blocks of
  240 frames at 24 kHz starting at sample zero. On acceptance, relinquish
  the slot until its terminal callback. On rejection, keep ownership.
- Advance `SteppedClock::step()` once per 10 ms and poll each port. Each
  poll processes at most one elapsed tick. Poll again to catch up. Read
  the valid prefix from each callback. At EOF any surplus requests receive
  `io_error`. A final short block seals its direction automatically.
- Call `drain()` after the last full block or `cancel(generation)` to
  purge. Keep polling until idle before starting a newer generation.
  While running, empty capture ticks advance the sample position and
  empty playback ticks insert silence without advancing the core clock.

The box resampler averages input intervals in proportion to overlap.
Every full tick maps 441 or 480 host frames to 160 capture frames and
240 playback frames to 441 or 480 host frames. A fractional final interval
uses only valid samples and counts once. This simple filter targets simulator
timing. It provides limited rejection above the destination Nyquist frequency.

## Interactive composition

Configure with `-DMIKROBI_HOST_SDL=ON` and an installed SDL 3.4.22 CMake
package. Link `host_audio_sdl`. Initialize SDL audio in the composition,
use a real HAL monotonic clock and open `SdlSpeaker(rate)` for playback.
Only call `SdlMicrophone::open(MicToken::enable)` after explicit user opt-in.
The device starts paused. Capture resumes on first admission and pauses
on cancellation or drain. Keep private input volatile and stop capture
before playback. Destroy the ports and devices before shutting down SDL.

Poll capture at least every 10 ms with two or more loans ready. Each poll
can consume up to two complete device blocks to absorb clock drift. The
put callback and reader check total available PCM against the 100 ms limit.
Overflow clears the backlog and fails the generation with `io_error`.

SDL receives a 512-frame hint before open. The speaker uses the actual
device period converted to stream frames, rounded up. Open fails for
unknown periods or periods over 50 ms. The period is read once, so reopen
the speaker after the default output moves to another device. With sufficient loans, playback
targets one period plus 10 ms and refills in whole blocks. Queued PCM
stays below 70 ms, excluding downstream device and acoustic latency.
Keep up to seven loans ready for long periods and poll frequently enough
to return and resubmit slots between pulls. The tests use 1 ms polls.

When no media is ready, a sub-block remainder triggers
a flush. Silence is inserted only on an empty queue. `device_underruns`
counts active SDL pulls requesting additional input. SDL estimates the
byte deficit, so count events only. `underruns` includes those events and
software silence insertions.

Playback completion measures consumption at the stream boundary. It gives
no acoustic timing guarantee. Expiry of a fully consumed block reports
`timed_out` with its full prefix and preserves neighbouring loans. Expiry
with frames still queued purges the stream and reports each rendered
prefix. Other interrupted loans receive `io_error`.
