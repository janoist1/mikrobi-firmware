# Firmware architecture

Compile one portable C++ core into two applications. The first is a macOS/Linux sim robot. The second runs on the T25S with ESP-IDF v6.0.2. The existing ESP32-S3 has two LX7 cores at 240 MHz, 16 MiB flash and 8 MiB octal PSRAM. Use the existing single microphone, ES8388, small speaker, JD9853 296 × 240 display, GC0308 camera, buttons, battery monitor and BLE central. No hardware work. Preserve Hungarian behavior and the [v1 contract](../../mikrobi-server/docs/PROTOCOL.md). Use [MIGRATION](../../mikrobi-server/docs/MIGRATION.md) for comparative runs and rollback and the [firmware scorecard](SCORECARD.md) for absolute gates.

## One core, two targets

FW-058 owns the HAL interfaces and a shared list of core sources. The host CMake entry and the ESP-IDF build consume that list. Keep the existing component tree. Put portable logic in the leaf components and platform implementations at the edges. CI rejects direct IDF, FreeRTOS, SDL and OS imports in the core. Platform headers, handles, threads, TLS libraries, inference kernels and hardware ownership stay behind the ports. Use independent build directories and compare the linked source lists in FW-066.

Both targets run the same session state machine, wire parser, WSS ordering, Opus framing, PCM timeline, pre-roll and drain policy, wake-event handling, eyes engine and raster, typed commands, resource policy and settings readers. Bind each robot's ports at composition. Exchange bounded values and owned buffer indexes, clocked events, deadlines and cancellation generations. Return buffers once, including on failure. Inject errors at the same boundaries on either target. No parallel simulation implementation of a turn.

| Thin HAL boundary | macOS/Linux sim robot | ESP-IDF T25S |
|---|---|---|
| Capture and playback | Sound card mic/speaker or deterministic WAV input and synthetic test sink. Normalize host rates at the edge. | I2S DMA, ES8388, amplifier and measured TX completion |
| Display and controls | Desktop window using SDL or a reviewed equivalent, headless pixel sink, keyboard press/hold/release | JD9853 dirty strips, buttons, volume, backlight and battery monitor |
| Network | Normal host sockets and validated TLS to loopback or approved staging only | Wi-Fi, IDF sockets, TLS and power-save controls |
| Storage and updates | Isolated files per synthetic robot, fake flash with interruptible writes | Versioned app records, preserved Wi-Fi ownership, inactive partition and health APIs |
| Time and work | Real monotonic pacing or a stepped clock, injected UTC and deterministic event pump | Monotonic timer, synchronized UTC and FreeRTOS tasks, queues and notifications |
| Wake and speech processing | Scripted detector events or a cleared portable reference model, portable filters | Qualified TFLM/esp-nn, esp-dsp and optional ESP-SR behind callbacks |
| BLE and camera | Scripted bag peers, loss and checkpoint faults, synthetic image and lease failures | NimBLE central and GC0308 with exclusive DMA and radio leases |

## Sim robot

1. **Interactive.** FW-059–FW-062 compose the native desktop target. Start with a keyboard press or injected wake, speak Hungarian into an explicitly enabled mic, observe eyes, hear the response, resume and cancel. PR-023 requires a live provider exchange under owner-approved limits. Keep microphone data volatile and disable real effects. W1 requires no physical robot, IDF toolchain or restricted ESP libraries.
2. **Headless.** Use a fixed seed, scripted events, approved WAVs, a fake clock and a null or numeric sink. Run without microphone, speaker or display access. The reported precedent is the legacy `firmware/boards/ai-chatbot-t25s/eyes_host.cc` and its 32,665-frame parity test. FW-025 repeats the comparison with approved inputs, deterministic ticks and frame digests before UI changes are accepted. A desktop redraw cannot establish panel-visible latency.
3. **Golden audio.** FW-063 pins fixture revision, input rates and levels, block indexes, expected VAD and pre-roll boundaries, valid decoded lengths, playout drain and per-case tolerances. Require exact event order and sample counts. Set signal and detector tolerances in advance where implementations vary. Seed a one-block shift, dropped prefix and stale post-cancel audio to prove failure detection. PR-017 runs v1 positive and negative vectors and exchanges C++/Python bytes on CI. Repeat on each media or protocol change.
4. **Fixture custody.** Required public or shared CI uses generated, approved synthetic signals and Hungarian fixtures only, with local provider doubles. Existing robot-mic clips are reported in the legacy workspace at `docs/samples/`. Leave them there. Only the owner may enable an isolated private regression runner with authorization, consent and rights for each input, read-only in-place access, no external traffic and no media artifacts or logs. Export only approved aggregate numeric comparisons. If unavailable, record that gap. Never use private recordings to refresh repository goldens.
5. **N robots.** FW-064 creates independent core instances with isolated files, sockets, principals, epochs and clocks. Use real pacing for performance, deterministic time for fault cases. Start with one, then four across at least two synthetic households. Overlap two turns, stall and replace a peer, deny foreign resume and check every queue and teardown. Add an isolated web demo as one more v1 client outside N. [Server load tests](../../mikrobi-server/docs/ARCHITECTURE.md#sim-and-load-tests) repeat the same model on the Pi with one T25S and three sim robots.

## Emulation limits

Start FW-065 with FW-004 in W2. On the planning Mac, `qemu-system-xtensa --version` reported Homebrew QEMU 11.1.0 on 2026-12-21. Its `-machine help` listed no `esp32s3`. The [IDF v6.0.2 guide](https://docs.espressif.com/projects/esp-idf/en/v6.0.2/esp32s3/api-guides/tools/qemu.html) requires Espressif’s fork. In that checkout `docs/conf_common.py` includes S3, `tools/tools.json` recommends `qemu-xtensa` version `esp_develop_9.2.2_20250817` for S3, and `tools/idf_py_actions/qemu_ext.py` selects `-M esp32s3 -m 32M`. The generic binary cannot run this gate.

After tool and license review (IDF lists GPL-2.0-only), use `python "$IDF_PATH/tools/idf_tools.py" install qemu-xtensa` and re-export the IDF environment. Check the resolved version and machine list, then boot a known-good fixture before trusting failure cases. Use `idf.py qemu --flash-file test-flash.bin` with a disposable synthetic image matching the configured flash size and bootloader, partition table, OTA data and app offsets. Disable guest networking with `--qemu-extra-args="-nic none"`. Stub unsupported peripherals. Check the selected partition across boots, pending verification, confirmation, crash before confirmation, rollback and interrupted versioned NVS migration. Preserve the test image across restarts within a case. These are proposed firmware tests. The guide establishes flash-image support, leaving each path to be proved on the pin. Missing support stays open.

Keep portable behavior on the sim. The optional IDF Linux target can test supported SDK wrappers with mocks. Neither target emulation nor host tests qualify real boot times, per-core CPU, RAM/DMA, I2S or codec, radio, acoustics, camera, panel, power or installed recovery. A virtual framebuffer or Ethernet cannot establish board behavior. Apply the [flash gate](../../mikrobi-server/docs/MIGRATION.md#flash-gate) before the single FW-069 load probe and later [device qualification](SCHEDULE.md).

## Decisions and boundaries

Lean C++ with exceptions and RTTI off supports existing drivers and TFLM while making object lifetimes explicit. Keep C for driver interfaces and reviewed libraries. Fix capacities at initialization. Pass block indexes, clocks and generation numbers across tasks. No hot-loop heap growth, I/O under a ring lock, unbounded waits, asynchronous callback with a borrowed stack pointer, or synchronous tool calls on the control loop.

| Planned owner | Owns and exports |
|---|---|
| `components/hal/`, `host/` | Portable interfaces, shared source manifest, desktop and headless composition, host drivers and N-client launch |
| `main/`, `profiles/` | Composition, IDF lock, board selection, local readiness milestones, diagnostic vs release flags |
| `components/board` | Power and pin sequencing, I²C serialization, display and codec handles, button events, battery and volume |
| `components/audio`, `dsp`, `wake`, `opus` | I2S DMA clock, sample-indexed mono PCM, conversion, gain, VAD, models, frame pools and codec state |
| `components/session`, `wire`, `net` | Legal transitions, turns, playback epochs, message validation, one ordered WSS writer and reconnect supervisor |
| `components/ui`, `cues` | Eyes, minimal text overlay, local earcons, error clips, task indication and drain reporting |
| `components/resources`, `power` | Exclusive resource leases, power mode, admission, bounded cleanup and failure accounting |
| `components/camera`, `provision`, `bag`, `schedule`, `tools` | One camera lease, QR, vision, bag transfer, local clock triggers and typed calls |
| `components/update`, `store`, `diagnostics` | Local health, persistent schema, A/B, bounded flight recorder and developer console |

**State.** Reset → local ready → wake monitor → listening → thinking → buffering → playing → drained → resume or idle. Track cloud connectivity independently. Sleep, setup, notification and maintenance have explicit entry and exit. A button can open, stop or cancel. An epoch change invalidates all queued output, reset work, pending cues and late decoder callbacks. Local cancellation drops buffered media before waiting for a peer. Never stream the mic during playback. Future overlap requires a qualified board/profile capability and an explicit negotiated grant.

## T25S execution plan

Provisional FreeRTOS values, measured again on each profile. Priority increases with the number. Stacks are in bytes expressed as KiB. Check driver-created tasks, interrupt assignment and high-water marks on the actual build.

| Core | Task or service | Priority | Initial provision and rule |
|---|---|---|---|
| 0 | Wi-Fi, BLE, timers, event loop, lwIP | SDK | Keep vendor requirements. Compare explicit TCP/IP pinning with default. |
| 0 | Session and health | 8–10 | 5–8 KiB internal. Consume bounded events. No network waits. |
| 0 | WSS I/O and TLS | 6–8 | Start internal, size from handshake and reconnect. One writer, bounded receive dispatch. |
| 0 | Optional job control, flash | 2–3 | Reuse workers. Internal stacks for radio/flash. Only qualified pure data work can move out. |
| 1 | RX and TX service | 16–18 | RX 5–6 KiB and TX 4 KiB internal. DMA completion notifications, no processing in ISR. |
| 1 | DSP and wake | 12–14 | Hot scratch internal. Measure vendor tasks and feature step tails. |
| 1 | Opus owner | 9–11 | Start 24 KiB internal. Decode first when TX is low. Bound each encode pass. |
| 1 | Eyes raster and flush | 1–2 | PSRAM render state. Skip a frame when media is late. Yield to idle watchdog. |

Aim for ≥25% core 1 idle in steady voice windows with capped eyes. At 10 ms input cadence, track ISR-to-run delay, worst service interval, depth and missed descriptors. Allocate roughly 0.3–0.8 ms to RX/conversion per 10 ms, 2–5 ms per 20 ms encode and 0.6–2.4 ms per decode as experiments. Separate wall time from scheduler CPU. Diagnose unpinned activity with switch traces. Zero lost capture blocks and unexplained underruns take priority over average CPU.

## Assembly and SIMD

No hand-written assembly by default. First use the esp-nn S3 optimized kernels for TFLM/microWakeWord, esp-dsp PIE routines for FIR/resampling, ESP-SR for qualified speech processing and SDK hardware AES/SHA/RSA for TLS when FW-051 passes. FW-044 checks available legacy maps and approved numeric evidence. FW-057 must verify actual optimized dispatch and time the front end and both models using per-task FreeRTOS run-time stats and cycle counters. The legacy optimized flags document the configuration. The ~24% single-core share remains an estimate until paired measurements.

Consider PIE intrinsics or a small assembly routine only for a loop consuming ≥5% of one core under a representative workload, with ≥10% the normal threshold for assembly. Keep a readable C reference and bit-exact vectors or an explicit numeric tolerance with audio/quality tests. Compare before/after cycle p95, whole-core load, audio counters, IRAM/stack and portability. Later candidates are the eyes rasterizer after dirty rectangles and internal-RAM line buffers, and PCM conversion after library/portable profiling.

## Audio path

1. Hold ES8388 at 24 kHz duplex, two 16-bit slots. Check actual microphone slot, returned sample counts and PGA restoration on input enable. Start with six 240-frame RX descriptors and four to six TX descriptors. Each stores 10 ms or 960 B. DMA capacity is reserve. Only prime the needed playback depth.
2. Extract mono and convert once to 16 kHz. Account for resampler delay and align the same capture timeline to 160-sample blocks, detector, gain, history and speech. Meter clipping and near/far level. Noise suppression stays off by default and never feeds the detector, because it degraded wake detection on this board. Compare lean VAD with WebRTC NS and the ESP-SR AFE reference for the speech branch only, on identical quiet Hungarian input. Measure actual feed/fetch depth. AGC off initially. Remove software-reference AEC from the release path only after post-playback and false-wake tests. No acoustic interruption work.
3. Keep both microWakeWord models, a shared 30 ms window, 10 ms hop and per-model threshold/history from the manifests. Run inference in wake monitor. Keep the mic clock running through transitions. Bound valid history at 500 ms (16,000 B). Mark playback and measured acoustic tail dirty. Reset eligibility on discontinuity. Never send the old multi-second wake recording. If a cold connection loses the beginning, indicate retry.
4. Acknowledge a detected wake visually. For automatic resume use an eye cue and the first clean frame after drain. Remove the automatic listening sound and blanket 400 ms tail. Keep distinct explicit-start, end, completion and offline feedback where safe. Show the post-endpoint local heard-you cue separately from speech playback. The cue does not delay a ready answer. Compare clipping, self-triggering and the owner's cue preference. Start continuous upload within each explicit listening window. Local VAD supplies hints only. Any later suppression requires negotiated timed silence and separate ASR trials.
5. Produce 320-sample uplink and 480-sample downlink packets at 20 ms, test 60 ms fallback and optional 40 ms. Measure VBR peaks, Hungarian recognition, writer CPU and stack across complexity 3–5 and Audio/VoIP. No DTX or FEC by default. Keep a separate history cursor plus ≤200 ms live upload. Use ≤240 ms compressed download, normally prime 40 ms and adapt within 20–100 ms at 20 ms frames. Keep 80 ms hot PCM per direction. Decode at native 24 kHz. Fence old streams before accepting the next. Mark PCM submission, TX progress and independently observed acoustic start and tail.

## Memory and contention

These are trial budgets from the verified assessment. Compare map plus measured free memory at each state. Internal DMA is a subset of internal SRAM. IRAM and static DRAM reduce the available heap. Never add nested categories or treat a lifetime minimum as a state measurement.

| Resource | First reservation or check |
|---|---|
| Static and system | Review IRAM near 105 KiB and DRAM data/BSS near 61 KiB against the new map. Allow 25–40 KiB for driver/system stacks, 40–60 KiB for permanent app stacks. Reconcile actual totals before enabling optional work. |
| Internal DMA and hot data | Reserve audio DMA 11–14 KiB, LCD strip 6–8 KiB and hot PCM plus descriptors 8–12 KiB first. Keep ISR code, routing and driver-required state internal. |
| PSRAM | Wake 80–160 KiB, history and compressed pools 96–192 KiB, eyes 320–480 KiB, bounded UI up to 1 MiB if needed. One camera or bag job up to 1 MiB. Trial 128–352 KiB for transient networking. |
| Radio and camera | BLE provisionally costs 35–45 KiB internal. Current camera geometry needs roughly 30 KiB DMA payload plus overhead. Require ≥36 KiB largest DMA before a late acquisition and check remaining floors. Prefer a reserved block if allocations race. |
| Floors after permanent pools | At stable connected idle ≥95 KiB free internal and ≥32 KiB largest internal DMA. During speech and the bag BLE handoff ≥40 KiB minimum internal and ≥32 KiB largest internal DMA. Aim for ≥2 MiB contiguous PSRAM at stable boot and ≥1 MiB after optional work. Compare relative gains as well. |

Measure before, peak and after cleanup. Keep full-size Opus stack until a separate PSRAM trial shows safe placement, no cache-off callbacks, no flash transactions and equivalent deadlines under stress. A historical 2,584 B spare makes blind shrinking unsafe. Start with dynamic external TLS buffers and a 16 KiB RX limit. A small Opus payload gives no guarantee about TLS record size. Legacy used software AES to save internal memory. FW-051 compares stock hardware accelerators with software on the negotiated TLS path and keeps the passing profile. FW-052 repeats headroom and audio under BLE contention.

### Admission rules

- Acquire leases in one resource owner. Serialize cold handshakes, optional HTTPS, BLE scans/transfers, camera/QR and flash peaks. Preflight total free, largest block, heap after allocation, radio and CPU. Voice wins. Pause a job at a confirmed checkpoint or return busy with a bounded retry. A timed-out job retains its lease until callbacks have drained. Count rejects and prohibit indefinite starvation.
- Render procedural eyes at 10–15 drawn fps while talking. Keep overlays for captions, QR state, departures and errors. Limit dirty strips, suspend rendering as well as backlight when dimmed. Use lightweight direct LCD updates and retain LVGL only if a measured overlay need justifies a capped pool.
- On powered idle hold WSS warm. Trial a 60 s battery conversation window, then power save while voice wake remains available. Dim after five idle minutes. Measure energy and cold reconnect before adopting any button-only sleep. Record battery/charging warnings. Lazy camera acquisition uses one QVGA frame burst. Pause audio explicitly in provisioning. Start BLE bulk upload only while idle. If a wake arrives during transfer, bound and measure the real overlap through checkpoint and radio release, prioritize voice, then resume one verified resource. Let transit work expire during speech.

## Boot and release

Boot the minimal local UI, button and audio path before network readiness. Start networking in parallel only after essential reserves. Target first visual ≤1 s, codec ≤1.5 s, local wake ≤2.5 s from reset, known-network address median ≤5 s and healthy cloud hello median ≤6 s. Record model warm-up and actual phrase acceptance separately. Defer OTA lookups, full assets, camera and BLE.

Preserve installed layout, two 4 MiB app slots, 1 MiB model area and 6.875 MiB asset area. Aim for 3.2–3.4 MiB linked, ≤3.5 MiB packaged per application. Embed minimal offline recovery, both essential models and boot UI if they fit. Keep legacy resources immutable while any fallback needs them. Import supported legacy settings read-only into a versioned namespace with atomic promotion and prior-reader support. Retain the saved Wi-Fi store, explicit owner provisioning for native credentials and an independent legacy rescue identity. No NVS erase on mount or migration failure. Only after both readers are ready, trial two ≤3 MiB verified resource banks and redundant compatibility records. Fall back to embedded resources and frozen packs if capacity or transition safety fails.

Install only in maintenance with adequate supply, audio quiescent and a known recovery path. Download to the inactive slot. Check board, version, byte count, digest, manifest compatibility and image validity. Require installed layout and bootloader rollback support demonstrated on this device. FW-045 separates build, preflight, app-only write and owner boot selection. FW-010 orchestrates approved steps using prebuilt images. A required bootloader or partition change triggers the separately approved recovery path in MIGRATION. A pending image confirms locally within 30 s once configuration, essential resources, DMA progress, wake initialization and watchdog checks pass. Roll back on failed health or reset before confirmation. Server failure alone never invalidates local health. [Recovery sequence](../../mikrobi-server/docs/MIGRATION.md#slot-and-data-recovery) covers temporary pilots, the final two Mikrobi slots and return by re-flashing the archived legacy binary and restarting the matching legacy add-on. Preserve the archive independently of flash.

Preserve an artifact verification interface, packaging margin, separate identity and provisioning boundaries and flash-safe update semantics. Authenticated HTTPS and a digest provide the phase 1 delivery checks. Signed OTA, secure boot, flash encryption, factory enrollment and irreversible device settings belong to a later product phase.

## Port and rewrite policy

| Source | Disposition and rights check |
|---|---|
| `firmware/xiaozhi-esp32/LICENSE` | MIT at the inspected root. Retain copyright and permission text for permitted code ports. Audit embedded third-party files independently. Rewrite the application loop, queues, session, network lifetime, startup, settings and release logic. |
| `firmware/boards/ai-chatbot-t25s/` | Reuse board facts, reviewed ES8388 setup, eyes engine/state/raster, earcons, bag operations, QR parser and scheduler rules. Check authorship of out-of-tree code and recovered initialization material separately. No stock binary, extracted art or assumed blanket MIT grant. |
| `quirc_LICENSE.txt`, managed components | Preserve quirc ISC notices and TFLM Apache-2.0 obligations. Inspected ESP-SR and Espressif audio codec licenses restrict use to Espressif products. Isolate them behind adapters. Check actual component pins, Opus, fonts and other media notices. |
| `main/audio/wake_words/micro_models/` | Review both weights, manifests, synthetic training voices, datasets and distribution rights independently. Keep local-only assets out of public releases. Replace or retrain any uncleared asset before its intended use. |

Drop generic board catalogs, unused wake engines, stock cloud activation, generic themes and alternative transports. Keep the legacy fork as a reference and migration fallback only. FW-003 owns the provenance register including host audio, SDL, TLS, test data and model rights. Keep Espressif-only libraries off the host. No unclear material enters an image without resolution for that use.
