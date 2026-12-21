# Host audio · FW-059

Link `host_audio` and include `audio/wav.hpp`. Construct one `Pool` and clock
per simulated robot. Keep each endpoint, receiver context and pool alive
through drain. Call both ports serially from the owner. Each handles up to
four loans. The eight slots in a pool contain native mono PCM16.

## Headless pump

- Give `Wav` a pointer and length for a complete immutable synthetic file.
  Keep the bytes alive. Parsing and file loading happen before the pump.
  A zero rate signals rejection. The accepted format is RIFF/WAVE with a
  16-byte PCM format chunk, one or two channels, 16 bits and 16, 24, 44.1
  or 48 kHz. A stereo frame becomes the arithmetic mean of both channels.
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

Playback completion measures consumption at the stream boundary. It gives
no acoustic timing guarantee. A queued timeout purges the stream and reports
each rendered prefix. Other interrupted loans receive `io_error`.
