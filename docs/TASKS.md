# Firmware work breakdown

**76 firmware tasks** · 49 h 20 min of agent effort. [Device calendar](SCHEDULE.md) · [Server and shared tasks](../../mikrobi-server/docs/TASKS.md) · [Protocol](../../mikrobi-server/docs/PROTOCOL.md) · [Measurement and rollback](../../mikrobi-server/docs/MIGRATION.md).

## How to take one task

Use the [joint booking](../../mikrobi-server/docs/SCHEDULE.md#parallel-sessions) for wave order and the **Needs** list for hard dependencies across lanes. Claim the task, paths, build revisions and shared protocol revision (`v1.0`, frozen by PR-005) before editing. W0 freezes scoring. W2 freezes available M0 observations and the gap list. PR-003 completes matched A evidence in B2. Device rows stay open through sim exits.

Estimates include tests and handoff. **S** ≤15 min, **M** >15–45 min, **L** >45–120 min of agent effort. Split larger work. **Bench** adds direct **Operator** and **Unattended** robot minutes. **Owner** decisions, approvals and listening can overlap. **Calendar** shows minimum waits or service checks. Count timed cohorts once. The schedule reserves setup and return separately.

**SIM-only** uses no reserved robot time. This includes host tests, cross-builds, emulation, packaging and review of approved evidence. PR-023, PR-024 and PR-018 require separate live approval with sim clients. **BENCH-required** needs the physical robot under the [flash gate](../../mikrobi-server/docs/MIGRATION.md#flash-gate). PR-026 observes daily service outside [operator windows](../../mikrobi-server/docs/SCHEDULE.md#robot-reservations). Only FW-069 uses the T25S before sim feature completion. Its result gates W5, leaving W3–W4 development independent.

**Own** lists future edit boundaries, relative to this repository. The task also owns its namespaced tests under `tests/<ID>/`. Consumer tests read shared vectors without editing them. Directory ownership includes all descendants. Shared build files and parent composition stay with the explicitly named owner. Each component registers its own leaf metadata. An integration owner connects modules through its own composition files. Ask the named owner to make any change to a shared build file, contract or module. A gate cannot be closed on a mock if it specifies a board or service outcome.

## Legacy path legend

All references are read-only. Source means a port candidate or behavioral reference, subject to the [architecture](ARCHITECTURE.md) provenance rules. New components follow the new specifications. No fork source, credentials or runtime data are part of this plan.

| Prefix | Base relative to the parent workspace unless noted |
|---|---|
| F | `firmware/xiaozhi-esp32/`, assessed at `009edb58` plus working changes |
| B | `firmware/boards/ai-chatbot-t25s/`, check against the installed board copy |
| S | `main/xiaozhi-server/` of the supplied `server-ai-robot` snapshot, reproducible from `server/xiaozhi-esp32-server` at `fork/ai-robot` revision `d1aba69b` |
| W | Same server subdirectory in `feat/web-demo` at `8340af0f` |
| H | `server/` including `ha-addons/` and `tools/` |
| T | `tools/` including `fw/` and `robot_cmd.py` |
| D | `docs/` in the legacy workspace. `OWN_STACK_ASSESSMENT.md` matches the verified assessment. |

Release evidence is tracked in the [scorecard](SCORECARD.md). The [joint schedule](../../mikrobi-server/docs/SCHEDULE.md) is authoritative for dates and reservations. Read only approved source references. Never access recordings or private runtime data in a coding session.

## W0 · Contracts and host foundations

### FW-058 · Define the portable core and HAL

**M · 40 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** none · **Lane** Core

**Own** `components/hal/`, `host/CMakeLists.txt`, `host/cmake/`

**Status** Implemented in W0, see [evidence](evidence/FW-058.md).

Define bounded C++ interfaces for audio input/output, display, buttons, network, storage, monotonic and wall time, BLE, camera, power and wake inference. Publish the shared source list, dependency rules and host build entry point. Each component owns its leaf registration.

- **Accept** Build a minimal fake-driven core on macOS and Linux without IDF, FreeRTOS or UI headers. The same source list feeds FW-004. Specify sample clocks, nonblocking callbacks, ownership, failure and cancellation for each port.
- **Verify** Compile strict fake implementations, inject a forbidden platform include and check a timed-out buffer returns once. Use separate build trees per session.
- **Source** The two-target design in [Architecture](ARCHITECTURE.md#one-core-two-targets).

### FW-003 · Clear board and media provenance

**M · 40 min** · **SIM-only** · **Bench** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** none · **Lane** Rights

**Own** `docs/provenance/`

**Status** Implemented in W0, see [evidence](evidence/FW-003.md).
Record file origin, revision, owner, license, permitted use, notices and replacement option for each candidate component and asset.

- **Accept** Every port has a decision including out-of-tree board code, quirc, models, training voices, audio, fonts, SDL, host audio, socket libraries and vendor libraries. Record host and T25S rights separately. Hold unresolved material.
- **Verify** Compare the ledger to both board trees, managed component licenses and model manifests. Review intended household use.
- **Source** `F/LICENSE`, `B/quirc_LICENSE.txt`, `F/managed_components/`, `D/MICRO_WAKE_WORD.md`

### FW-002 · Build the device trace probe

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** PR-001 · **Lane** Trace

**Own** `tools/trace/`

**Status** Implemented in W0, see [evidence](evidence/FW-002.md).
Implement the device half of the proposed measurement contract. Filter LATENCY and heap lines at capture. Treat absent legacy runtime and boot markers as unknown. Leave the reference unchanged.

- **Accept** One turn, abort, core counter wrap, new task, missing end and allocator peak produce correct numeric results. No raw serial output or hot-path printing.
- **Verify** Run synthetic trace tests against known deltas, show 1 s and 5 s CPU windows and measure external collection overhead in PR-003.
- **Source** `F/main/application.cc`, `B/dev_console.cc`, `T/robot_cmd.py`

### FW-006 · Reserve pools and resource leases

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-003 · **Lane** Memory

**Own** `components/resources/`

**Status** Implemented in W0, see [evidence](evidence/FW-006.md).

Define a portable policy for early allocation, packet and PCM ownership, protected control credits and admission for DMA, BLE, camera, TLS and flash.

- **Accept** All reserved blocks returned after 1,000 synthetic transfers. A fragmented pool refuses camera. Voice cannot wait on a worker lock.
- **Verify** Inject allocation failures and racing claims. Inspect simulated capability snapshots. FW-066 checks the target map.
- **Source** `B/bag_manager.cc`, `F/main/audio/audio_service.h`, `D/FW_PERF_REVIEW.md`

### FW-008 · Define rollback-safe settings

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-003 · **Lane** Recovery

**Own** `components/store/`

**Status** Implemented in W0, see [evidence](evidence/FW-008.md).

Use the storage HAL for versioned typed settings, opaque identity interfaces, prior-reader defaults and atomic app records. FW-046 owns the legacy import and FW-047 owns the transition trial.

- **Accept** Interrupted, invalid or corrupt new records recover previous values. Older supported reader ignores fields it cannot read, shared NVS is never erased and diagnostics contain no private data.
- **Verify** Run a synthetic two-reader test interrupting each write. Reject invalid version, out-of-range and oversized data.
- **Source** `F/main/settings.cc`, `B/mic_level.cc`

### FW-059 · Connect host sound and WAV streams

**M · 40 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-003 · **Lane** Host audio

**Own** `host/audio/`

**Status** Implemented in W0, see [evidence](evidence/FW-059.md).

Feed the audio HAL from a host sound card or deterministic synthetic WAV source. Send playout to the speaker or a test sink. Convert host format at the boundary, preserve the core sample timeline and stream private input only in memory.

- **Accept** No default mic access. File mode runs unattended without sound hardware. Fixed 10 ms blocks, short reads, silence, backpressure, underrun and final drain have deterministic counts. Only synthetic tests may create disposable output WAVs.
- **Verify** Run tone and impulse playback, loopback and partial EOF tests at two host rates. Confirm cancel clears queued output. PR-023 owns the interactive check.
- **Source** FW-058 audio interfaces and the firmware audio path.

### FW-060 · Show eyes and accept keyboard controls

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-003 · **Lane** Host UI

**Own** `host/desktop/`

**Status** Implemented in W0, see [evidence](evidence/FW-060.md).

Render the shared pixel buffer in a desktop window on macOS and Linux using a reviewed SDL backend. Map keyboard press, hold and release to physical button events. Provide a headless framebuffer sink.

- **Accept** Start, stop, abort and volume produce the same events in a script and the window. Closing the window drains resources. Presentation stalls never block audio.
- **Verify** Compare deterministic frame digests across sinks at fixed virtual times. Exercise key repeat and dropped frames. FW-025 owns the reference comparison.
- **Source** B/eyes_host.cc and the reported 32,665-frame parity run. Verify reuse rights first.

### FW-061 · Provide host sockets, clocks, files and peripheral doubles

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-003 · **Lane** Host HAL

**Own** `host/platform/`

**Status** Implemented in W0, see [evidence](evidence/FW-061.md).

Implement normal sockets with validated TLS, isolated per-robot temporary files and monotonic real or stepped clocks. Inject button, power, wake, BLE and camera events and synthetic frames through the HAL.

- **Accept** A restarted simulated device reads only its own synthetic settings. Host identity is injected separately. Denied leases, delayed callbacks, disconnects, clock jumps and failed storage commits are reproducible.
- **Verify** Use a local trusted test endpoint and two separate roots, simulate resource failures and verify no reads from device configuration or home directories.
- **Source** FW-058 ports and [host scenarios](ARCHITECTURE.md#sim-robot).

### FW-050 · Create firmware host and bench harness entry points

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-002, PR-002 · **Lane** Test harness

**Own** `tests/harness/`, `tools/bench/`

**Status** Implemented in W0, see [evidence](evidence/FW-050.md).
Provide scripted HAL test doubles for monotonic time, I2S, flash, radio and peer faults and a filtered bench runner. Separate hardware preflight, manual authorization and diagnostic capture. Pin synthetic test fixture revisions.

- **Accept** Harness reproduces a wrap, missed block, reset, slow writer and interrupt-at-write with exact expected outcomes. Bench dry run prints only allowlisted metrics and never changes the device.
- **Verify** Check exact counters, timeout determinism and refusal without approved target. Feed numeric records through PR-002. FW-007 supplies the target records later.
- **Source** `T/robot_cmd.py`, `B/dev_console.cc`

### FW-049 · Gate portable builds and sim regressions in CI

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-050, PR-005 · **Lane** CI

**Own** `.github/workflows/ci.yml`, `tools/ci.sh`, `tools/gates/`, gate configuration and smoke targets.

**Status** Host gate infrastructure delivered early by owner request. The HAL, the harness and the wire contract have landed in W0. Register the headless, golden, conformance and stack suites as their owners land them. FW-066 enables the target job and freezes per-profile map ceilings. The hosted macOS and Ubuntu jobs run on every push to `main`, and a different model approved the gates. [Gate proof](quality/GATE_PROOF.md)

Run the locked [host quality commands](QUALITY.md#required-ci-on-every-commit), including the CMake/CTest sanitizer matrix, static analysis and dependency allow-list. Register FW-068 stack checks when available. Register the FW-062 headless scenario, FW-063 golden audio and PR-017 conformance jobs as required when their runners land. FW-066 owns the IDF matrix.

- **Accept** Both hosts build from clean inputs without IDF. CI fails on a seeded bad format, defect, crossing a declared layer and >600 physical lines of authored production source. Reviewed generated/vendor files have their own manifest. No flash, serial, network credential or publication path.
- **Verify** Run CI commands locally and on the authorized CI runner when available. Archive numeric size, notices and test results. Require successful CI evidence before PR-017 and release.
- **Source** New CI, using FW-058 host build definitions

## W1 · Hungarian conversation on the sim robot

### FW-012 · Condition one microphone stream

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-006, FW-050 · **Lane** DSP

**Own** `components/dsp/`

**Status** Implemented in W1, see [evidence](evidence/FW-012.md).

In the portable core implement one 24-to-16 kHz conversion, static gain, clipping meter, a VAD interface and a selectable reference front end for quality comparison.

- **Accept** Ten seconds of steady input yields 160,000 mono samples after accounted delay. Pauses, clipping and dropped blocks are observable.
- **Verify** Use calibrated tone, silence, quiet speech and discontinuity vectors. Check 10 ms alignment and fake front-end backlog. FW-029 measures vendor behavior.
- **Source** `F/main/audio/engines/afe_audio_engine.cc`, `B/mic_level.cc`

### FW-014 · Draw local readiness and wake feedback

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-006 · **Lane** Display

**Own** `components/ui/boot/`

**Status** Implemented in W1, see [evidence](evidence/FW-014.md).
Draw local eyes and status through the display HAL with bounded flush requests. Distinguish frame presentation from actual panel visibility.

- **Accept** Offline boot, wake and failure are distinct. A delayed fake flush drops a visual frame without blocking the audio owner.
- **Verify** Check frame snapshots, queue depths and flush timing. FW-016 confirms panel output in W5.
- **Source** `B/eyes_display.cc`, `B/eyes_raster.cc`

### FW-018 · Parse and emit Mikrobi v1

**M · 40 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** PR-005, PR-028, FW-006 · **Lane** Wire

**Own** `components/wire/`

**Status** Implemented in W1, see [evidence](evidence/FW-018.md).

Implement directional hello, bounded JSON, sample counters, binary header and strict stream checks. Validate the C++ binding against the pinned PR-028 schema. Consume shared vectors without editing them.

- **Accept** All mandatory vectors pass. Reject wrong kind, length, direction, sample count, wrap and unnegotiated overlap before decode. Version downgrade, resume and terminal event rules match PR-005.
- **Verify** Encode and decode the PR-005 fixtures for SV-020, including a 20 ms uplink and 60 ms downlink.
- **Source** New design from PROTOCOL, `F/main/protocols/protocol.h` for comparison

### FW-017 · Keep a bounded WSS session warm

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-061, FW-018, PR-005 · **Lane** Radio

**Own** `components/net/wss/`

**Status** Implemented in W1, see [evidence](evidence/FW-017.md).

Build a portable async WSS owner with keepalive, hello deadline, one ordered writer and reserved controls on the network HAL. Use FW-061 sockets now and FW-055 on the T25S. Track ready vs cold connection.

- **Accept** Handshake stays outside media tasks. Normal 250 ms blocked media-write deadline fences the socket. An abort interrupts the blocked transport within the shared 100 ms local deadline. Denials do not cause retry storms. Count full vs confirmed-resumed handshakes separately.
- **Verify** Run timeout, failed validation, delayed pong and power-save restoration tests with a simulated peer.
- **Source** `F/main/protocols/websocket_protocol.cc`, `B/net_probe.cc`

### FW-019 · Own Opus and its fixed queues

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-012, FW-006, PR-005 · **Lane** Audio

**Own** `components/opus/`

**Status** Implemented in W1, see [evidence](evidence/FW-019.md).

Use the portable audio HAL for bounded encode and decode, VBR cap, reset and priority by playout occupancy. Instrument codec CPU, age, bursts and stack.

- **Accept** 20/60 ms profiles round-trip at exact directional counts, optional 40 ms measured. Steady state allocates nothing per frame. Invalid packets leave epoch clean.
- **Verify** Decode reference signals across profiles, flood each queue, test short final packet and repeated reopen. Compare Audio and VoIP.
- **Source** `F/main/audio/audio_service.cc`, `B/mic_level.cc`

### FW-020 · Control half-duplex turns

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-018, FW-058 · **Lane** Control

**Own** `components/session/state/`

**Status** Implemented in W1, see [evidence](evidence/FW-020.md).

Implement event transitions, greeting vs ordinary capture, turn/stream fencing, button abort, resume and independent cloud status.

- **Accept** Duplicate closes and late callbacks cannot play prior PCM or reopen listening. Cancellation invalidates IDs and stops local media within 100 ms of local receipt or detection, including crossed cancels and wedged writes. Reject overlapping capture and playback.
- **Verify** Replay transition permutations including abort during buffering, network loss and immediate button retry.
- **Source** `F/main/device_state_machine.cc`, `F/main/application.cc`

### FW-021 · Open clean capture immediately

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-012, FW-058, FW-006 · **Lane** DSP

**Own** `components/audio/history/`

**Status** Implemented in W1, see [evidence](evidence/FW-021.md).

Use a 500 ms ring with explicit playback contamination, acoustic tail cutoff and one ordered pre-roll cursor. Use injected wake events and visual-only automatic resume. FW-013 later supplies detector events on target.

- **Accept** Ring ≤16,000 B, no duplicate or dirty samples. A prefix that expires gives an explicit retry. In PR-008 meet listen-resume → first ordinary write and tail → clean capture ≤100 ms medians, with no clipped prefix.
- **Verify** Replay near-tail consonants, long cold connect, wrap and clipped input. Measure actual acoustic tail during PR-008.
- **Source** `F/main/application.cc`, `F/main/audio/wake_words/wake_word_audio_cache.cc`

### FW-022 · Prime and drain playback

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-019, FW-018 · **Lane** Audio

**Own** `components/audio/playout/`

**Status** Implemented in W1, see [evidence](evidence/FW-022.md).

Implement adaptive watermark, stream fencing, drain and played-sample reporting. Bound priming independently of DMA capacity.

- **Accept** At 20 ms prime two packets normally, cap at 12 and handle a single-frame answer. Cancel mutes/drops stale playback within 100 ms of local receipt/detection and resets decoder state. Acknowledge actual played samples and stream ID.
- **Verify** Simulate jitter, expired stream, blocked control, short story and delayed TX completion. Assert queue and drain order.
- **Source** `F/main/audio/audio_service.cc`, `F/main/application.cc`

### FW-076 · A stall at the start of a reply does not lose the reply

**S · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-022, FW-062, FW-072 · **Lane** Audio

**Own** `components/audio/playout/`

**Status** Implemented on the host, see [evidence](evidence/FW-076.md). The server still cancels after 1 s without progress and needs its own change.

A pause of the network never ends a reply by itself. Give the network 10 s from the last packet to the next one or `media_end`, and the device its own 1 s to take what it was given. A prime holds media for 200 ms at most.

- **Accept** Pauses of 0.5, 1.2 and 3 s at the first packets, in a prime and in the middle cost time and no sample. A dead device is found in 1 s. A cancel in a pause mutes within 100 ms with the exact count.
- **Verify** Repeat each pause in virtual time, just under and at both limits, with a cancel, the end of the stream and a dead device.
- **Source** The open item of FW-022 on raised primes.

### FW-025 · Port expressive eyes and captions

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-014, FW-020 · **Lane** Display

**Own** `components/ui/eyes/`

**Status** Implemented in W1, see [evidence](evidence/FW-025.md). Open: the pinned pictures await owner approval, and parity with the legacy frames awaits the owner's rights decision.

Port state, engine and raster to the shared C++ core. Drive emotions, sleep, thinking, buffering, error and job badge from events. Reserve the transit line.

- **Accept** Compare every required state on the host. PR-008/PR-009 later require visible wake acknowledgement ≤50 ms median on an awake panel. A slow display sink never blocks capture. Record redraw age and drop counts.
- **Verify** Reproduce the 32,665-frame host parity comparison with approved deterministic state inputs and frame hashes. Review any intended differences. FW-029 checks panel contention with active eyes.
- **Source** `B/eyes_engine.cc`, `B/eyes_raster.cc`, `B/eyes_state.cc`, `D/display-eyes/`

### FW-062 · Compose the interactive and headless sim robot

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-059, FW-060, FW-061, FW-017, FW-020, FW-021, FW-022, FW-025, FW-050 · **Lane** Sim integration

**Own** `host/app/`

**Status** Implemented in W1, see [evidence](evidence/FW-062.md).

Link one portable session, media, wake-event and eyes implementation to the host HAL. Support interactive sound, scripted WAV and no-window modes with selectable loopback server and scenario seed.

- **Accept** Both platforms open a v1 socket, listen, drain and resume against a synthetic peer, then stop cleanly on cancel or disconnect. A scripted wake is labeled and conveys no detector evidence.
- **Verify** Replay a two-turn scenario twice with virtual time and compare ordered events and samples. Repeat in real time. PR-023 proves actual Hungarian dialogue.
- **Source** FW-058 build manifest and PR-005 vectors.

### FW-063 · Gate golden audio on both hosts

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-062, FW-012, FW-019, PR-002 · **Lane** Audio regression

**Own** `tests/golden_audio/`, `tools/golden_audio/`

**Status** Moved behind the first real conversation by the owner's decision of 2026-12-22. Open.

Version the synthetic corpus generator, expected numeric outcomes, thresholds and private runner interface. Check resampling, gain, VAD, history, Opus trim, playout and wake-event alignment. Add eligible model comparisons after FW-013.

- **Accept** Exact sample counts, packet order, no dirty pre-roll and no stale PCM. Pin tolerances per signal and detector before runs. A one-block shift, dropped consonant or stale tail fails. Baseline changes require review.
- **Verify** Run in required CI on generated WAVs. Separately allow the owner to run cleared robot-mic cases in place on an isolated private runner. Report only aggregate numbers, distinguish unavailable private coverage and never upload clips or expected speech.
- **Source** Owner-reported D/samples/ inventory and [fixture policy](ARCHITECTURE.md#sim-robot).

### FW-064 · Launch N headless robots

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-062 · **Lane** Sim fleet

**Own** `host/fleet/`

**Status** Moved behind the first real conversation by the owner's decision of 2026-12-22. Open.

Orchestrate N isolated instances of the actual sim robot against one selected v1 server. Assign deterministic scenarios, distinct test principals, files, clocks, seeds and bounded resources. Use real-time pacing for load.

- **Accept** Run N=1 and N=4 across two synthetic households. Overlapping local IDs, cancellation, a slow reader and reconnect on one peer leave the others unchanged. Report per-peer counts and runner saturation.
- **Verify** Compare one versus many, repeat seeded faults and check all processes, files and sockets close. Supply the launcher to SV-064, SV-034 and SV-046.
- **Source** Server [mixed-load gate](../../mikrobi-server/docs/SCORECARD.md).

### FW-068 · Prepare stack and linker-map budget checks

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-049, FW-050, FW-062 · **Lane** Resource checks

**Own** `tools/resource_budget/`

**Status** Moved to W2 in reduced form by the owner's decision of 2026-12-22. Open. FW-004 landed the app limit and the static RAM numbers from the target map.

Exercise stack high-water checks on host workers. Prepare linker-map accounting, baseline ceilings and synthetic fixtures for the W2 ESP32-S3 profiles. Extend the FW-050 scenario through its test interfaces with concurrent conversation, BLE, camera and OTA demand, using doubles for missing capabilities.

- **Accept** Host runs report peak stack use and pass the slack gate in [QUALITY](QUALITY.md). Synthetic maps report internal physical usage, DRAM and IRAM without double-counting aliases. Flash and PSRAM stay separate. FW-066 owns target workflow integration and freezes real per-profile byte ceilings in W2.
- **Verify** Deliberately exceed a host stack budget and each synthetic map ceiling. Reject missing section accounting and exercise policy denials and recovery through fake network, server and flash faults.
- **Source** [Firmware quality gates](QUALITY.md#required-ci-on-every-commit).

### FW-072 · Survive a delivery stall in a reply

**M · 40 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-017, FW-022, FW-062 · **Lane** Audio

**Own** the receive path of `components/net/wss/` and `components/app/link.cpp`

**Status** Implemented in W1, see [evidence](evidence/FW-072.md).

A stall of the network ends with all late packets at once. Leave what the playback pool cannot hold in the socket, frame by frame, and read on as playback makes room. Protocol v1.0 and the 240 ms limit stay.

- **Accept** A stall of 250–400 ms at the start or in the middle of a reply costs a pause and no sample. A local cancel mutes at once. A server that never paces ends in `backpressure`.
- **Verify** Stall and burst on the sim in virtual time, with the end, a cancel of either side and a lost connection behind the full pool. SV-068 repeats the stall between the real server and the sim robot.
- **Source** The stalled replies that the PR-017 relay found.

### FW-073 · Keep the last word of the server and listen only when asked

**S · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-020, FW-062, FW-072 · **Lane** Network

**Own** the write failure path of `components/net/wss/`

**Status** Implemented in W1, see [evidence](evidence/FW-073.md).

Check three open findings before the first conversation on a robot: whether a close 1007 or 1009 disables the robot, whether a failed write hides a verdict behind a held packet, and whether a late timeout or a second stop changes who may listen.

- **Accept** After 1007 or 1009 the robot reconnects with growing backoff. A close 1008 or the `retry_ms` of an overload counts although our write failed while a packet was held. A late failure keeps the resume advice, and no wake older than the last stop opens the capture.
- **Verify** Repeat each fault on the sim in virtual time. Fail the write as a completion, behind a written prefix and at submission. Restore the old turn rules and see the FW-020 tests fail.
- **Source** The FW-072 review and the open findings of FW-017 and FW-020.

## W2 · Target builds and one risk probe

### FW-001 · Identify A and the recovery path from existing evidence

**S · 15 min** · **SIM-only** · **Bench** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** PR-023 · **Lane** Recovery

**Own** `docs/bench/identity.md`

**Status** Reviewed offline in W2, see [evidence](evidence/FW-001.md). Open: the owner's confirmation, and the blocking rows for FW-045 in [identity](bench/identity.md#unknowns-and-contradictions).

Reconcile the owner's approved manifests and existing filtered observations for A, slot roles, SDK, models, board source, partition geometry, rollback and local rescue. Record drift without touching the T25S.

- **Accept** Identify app, bootloader, partitions, archived binary, matching add-on, assets and operator return procedure. Flag unknowns for FW-045. Every live preflight must confirm the installed state before writing. Stock is dispensable.
- **Verify** Compare approved metadata against maps and B. Use no private storage. Unsupported or uncertain geometry, rollback or archive access blocks writes, including the probe.
- **Source** `B/partitions.csv`, `T/fw/setup_board.sh`, `D/HANDOFF.md`

### FW-044 · Classify the available legacy wake evidence

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 5 min · **Calendar** 0 min

**Needs** FW-001, FW-002, FW-003, PR-002 · **Lane** Wake reference

**Own** `tests/board/wake_profile/`

Check `CONFIG_NN_OPTIMIZED=y` and `CONFIG_ESP_TFLITE_MICRO_USE_ESP_NN=y` against pinned maps, resolver registration and existing approved numeric observations for both models and front end. Use read-only reference results.

- **Accept** Record per-op classifications, observed cycles, overhead, migrations and core share against the ~24% estimate. Configuration alone proves no dispatch. Label absent historical counters unavailable.
- **Verify** Check C/reference outputs and ≥10 windows each of 1 s and 5 s at fixed clock and cadence where observable. Separate blocking and preemption. List missing observations in PR-020 for collection in PR-003. Never patch A. FW-057 proves native dispatch.
- **Source** `F/sdkconfig`, `F/main/audio/wake_words/micro_wake_word.cc`, `D/OWN_STACK_ASSESSMENT.md` (“CPU evidence and gaps”)

### FW-004 · Establish a reproducible T25S target

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** PR-023, FW-003, FW-058, FW-068 · **Lane** Build

**Own** `profiles/base/`, `CMakeLists.txt`, `tools/build/`, `main/CMakeLists.txt`, `main/bootstrap/`, `idf_component.yml`, `dependencies.lock`

**Status** Implemented in W2 for the first real conversation, see [evidence](evidence/FW-004.md). Nothing ran on a chip or in QEMU yet.

Consume the FW-058 core list. Pin IDF, compiler, components, exact target and two distinct output profiles. Supply build-only entry points, local CMake registration and an image/map manifest. Cross-build on the Mac against the reviewed layout manifest. FW-045 checks installed geometry separately. Start size, map, stack and FW-065 boot checks with the first build.

- **Accept** Two clean builds per profile produce identical app and layout digests, with map and toolchain manifest. Keep per-device inputs and write commands outside the build. Strip reproducibility-sensitive timestamps or derive them from pinned inputs.
- **Verify** Run two clean local builds in independent output trees. Compare sizes, SDK revision and partition definitions.
- **Source** `T/fw/build_host.sh`, `F/CMakeLists.txt`, `B/partitions.csv`

### FW-065 · Gate S3 boot and recovery in Espressif QEMU

**L · 75 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-008, FW-050 · **Lane** Emulation

**Own** `tests/emulation/`

Use the first FW-004 build on the Mac. Pin the IDF v6.0.2 `qemu-xtensa` fork and require `esp32s3` in the machine list. Boot a minimal HAL-stubbed target on synthetic flash. Run on every target revision via FW-066.

- **Accept** Assert boot and partition offsets, reject a misplaced app, verify OTA pending → valid and crash/reset before confirmation → rollback. Reboot on the same disposable flash to check interrupted NVS migration, old-reader recovery and idempotent retry. Require expected slot and state after each restart.
- **Verify** Pair good and broken fixtures, bound execution and fail on missing markers or unsupported cases. Exercise FW-009, FW-046, FW-038 and FW-039 as they land. No device dumps or hardware credit.
- **Source** [Emulation limits](ARCHITECTURE.md#emulation-limits).

### FW-066 · Add the IDF build matrix to CI

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-049, FW-065, FW-068 · **Lane** Target CI

**Own** `.github/workflows/t25s.yml`, `tools/target_quality/`

**Status** Started by FW-004: the hosted workflow, the app limit, the source list and the static RAM report. Open: ceilings, stack, boot, notices and lint.

From the first target revision run both profiles, FW-065 and the [package and map checks](QUALITY.md#required-ci-on-every-commit) on the Mac and in CI. Freeze static internal SRAM, DRAM and IRAM ceilings per profile. Enforce partition fit and notices. Check compiler stack-usage reports and worst call paths against task budgets as drivers and features land.

- **Accept** Both profiles build cleanly. The same portable source manifest is compiled on host and target. CI rejects an oversized image, an over-budget map region, a missing asset notice or a divergent core source list. No device access.
- **Verify** Seed each failure including a bad emulated boot and run clean builds twice. Compare linked sources after FW-067 and gate every FW-015 image. Keep host v1 and numeric summaries.
- **Source** FW-004, FW-049 and the device build scorecard.

### FW-070 · Keep every board fact in one profile

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-058, FW-003 · **Lane** Board

**Own** `profiles/boards/`

**Status** Implemented in W2, see [evidence](evidence/FW-070.md).

Describe the T25S in one versioned profile: pins, buses, codec, display size and pixel format, buttons, power, audio slots, flash and PSRAM, and a capability list. The build selects exactly one profile and generates typed constants for the adapters and the sim robot. Phase 1 ships the T25S only.

- **Accept** Drivers and the portable core contain no pin number, panel size or board name of their own. Eye geometry follows the profile's display size. An absent capability gives the port's defined unavailable result. The sim robot runs the T25S profile and a synthetic second profile with another display size and no camera or BLE.
- **Verify** Reject missing, duplicate and conflicting pins or unknown fields. Fail CI on board constants outside `profiles/boards/`. T25S eye frames stay identical to the FW-025 reference.
- **Source** `B/config.h`, `B/config.json`, `B/partitions.csv`, reviewed board facts from FW-003.

### FW-005 · Bring up rails, display and controls

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-070 · **Lane** Board

**Own** `components/board/`

**Status** Implemented in W2, see [evidence](evidence/FW-005.md). Open: the owner's decision about the panel tuning before the first flash.

Adapt reviewed pin and rail timing, I²C serialization, LCD strip, button and amplifier-safe defaults. Expose a minimal offline boot indication.

- **Accept** Driver init and failure order deterministic. First display and button markers generated with camera and network absent.
- **Verify** Run a host driver spy and compile target. Confirm actual panel and control timing in FW-016.
- **Source** `B/ai_chatbot_t25s.cc`, `B/config.h`, `B/README.md`

### FW-007 · Implement native diagnostics

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-002, PR-001 · **Lane** Trace

**Own** `components/diagnostics/`

Port the timing contract into fixed event storage and post-run reporting. Add developer-only runtime, heap and stack commands and small release counters.

**Status** Implemented. Host tests pass, and both target builds passed in hosted CI at `1fee6c9`. The console on a robot is open, see [evidence](evidence/FW-007.md).

- **Accept** All phase markers join the PR-001 schema. Counter rollovers handled. Release has no full console or raw packet logging.
- **Verify** Run the FW-002 parser on simulated records, inspect both maps and hand off target accounting to FW-016.
- **Source** `B/dev_console.cc`, `F/main/system_info.cc`

### FW-009 · Implement pending-boot health

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-008, FW-007 · **Lane** Recovery

**Own** `components/update/health/`

Integrate bootloader state, local watchdog, settings/resource checks and DMA/wake readiness. Add lab-only fault hooks.

- **Accept** Good offline image requests confirmation within 30 s. Missing DMA or broken resources never confirm. Network cannot veto healthy local boot. Recovery choice remains available locally.
- **Verify** Drive a fake partition state machine through pending, reset, invalid and valid paths. Check target linkage. Real proof in FW-016.
- **Source** `F/main/ota.cc`, `F/main/application.cc`, `B/partitions.csv`

**Status** Partly done: logic and host tests, not wired and no target adapter, see [evidence](evidence/FW-009.md).

### FW-045 · Build the app-only flash and layout preflight tools

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-001, FW-004 · **Lane** Flash tools

**Own** `tools/flash/`, `docs/bench/layout.md`

**Status** Implemented in W2 and tested on a fake robot, see [evidence](evidence/FW-045.md). The esptool backend never met a device. The owner decisions in [identity](bench/identity.md#open-for-the-owner) still block the first write.

Compare manifest geometry with the app-only layout. Implement a read-only inspector and an explicitly invoked app-only writer. Validate live slot, offsets, power, rollback support, recovery, manifest and bounds before each authorized write. Document the exception path.

- **Accept** A dry run shows exact allowed ranges without private metadata. Active slot, incompatible bootloader/layout, missing rescue, wrong image and erase/whole-chip requests fail closed. No writer runs by default or from CI. Preserve installed NVS, OTA metadata outside the sanctioned selection operation, models and assets.
- **Verify** Use a fake backend for both slot orders, truncated writes and out-of-app intervals. FW-069 rechecks actual offsets and app-only install under approval. Keep boot selection separately authorized.
- **Source** `B/partitions.csv`, `T/fw/otadata.py`, `T/fw/build_host.sh`

### FW-046 · Import legacy NVS through versioned readers

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-008, FW-001, SV-061, FW-004 · **Lane** Device migration

**Own** `components/migrate/nvs/`, `docs/bench/settings_compat.md`

Create an allowlisted, on-device, read-only settings reader for Wi-Fi profile ownership and settings versions. Keep both identity handles separate. Write validated app settings to a separately named namespace with last-write commit marker. Leave Wi-Fi SDK state and legacy namespaces untouched during the pilot.

- **Accept** Synthetic fixtures prove repeated boot does not duplicate or overwrite migration, unsupported/full/corrupt NVS falls back safely, and old reader remains usable after power loss at each write boundary. No NVS erase on init failure and no dumps. Token policy follows SV-061. The reader never copies tokens into fixtures or reports.
- **Verify** Compare pinned namespace/key layout privately, then use generated test stores with type, missing field, CRC and capacity cases. Rehearse interrupted promotion and identity reversal with doubles before FW-047.
- **Source** `F/main/settings.cc`, `F/main/main.cc`, `F/main/ota.cc`, `B/mic_level.cc`

### FW-010 · Prepare the scripted trial and rescue package

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-009, FW-005, FW-006, FW-045, FW-050 · **Lane** Build

**Own** `tools/recovery/`

Wrap FW-050 and FW-045 with one manifest-driven session command under the [flash gate](../../mikrobi-server/docs/MIGRATION.md#flash-gate). Pin the archived A manifest and staged return. Supply reusable steps for later qualification, cutover and audit plans.

- **Accept** Refuse to start without authority, offline evidence, stop rules and rescue. Reject active-slot writes, bad layout, oversized images and asset writes on the app-only path. Use only prebuilt artifacts. Keep operator checkpoints for each live action.
- **Verify** Dry-run both slot orders, missing counters, timeout, abort and failed return on fakes. Prove fail-closed behavior, filtered capture and escalation to the owner. Never write from CI.
- **Source** `T/fw/otadata.py`, `B/partitions.csv`, `D/HANDOFF.md`

### FW-011 · Service duplex DMA on core 1

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-005, FW-006, FW-007 · **Lane** Audio

**Own** `components/audio/driver/`

**Status** Implemented in W2, see [evidence](evidence/FW-011.md). Open: the hosted target build.

Adapt ES8388 setup and implement bounded RX/TX notifications, physical slot extraction, sample timestamps, TX occupancy and actual transfer checks.

- **Accept** Each 240-frame descriptor maps to 10 ms. Failed or short I/O increments distinct counters and never counts as success. Zero steady callback allocation in driver tests. FW-016 and FW-041 check physical loss.
- **Verify** Run fake I2S short reads, timestamp continuity and TX drain vectors. Capture real overruns at FW-016.
- **Source** `F/main/audio/codecs/es8388_audio_codec.cc`, `B/ai_chatbot_t25s.cc`

### FW-013 · Port both Hungarian detectors

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** PR-023, FW-004, FW-012, FW-003, FW-063 · **Lane** DSP

**Own** `components/wake/`, `assets/wake/manifests/`

**Status** Implemented in reduced scope: detector, wake turn, target engine and a build without models. Host tests and the target build pass, the robot is open, see [evidence](evidence/FW-013.md).

Bind the approved int8 models to the HAL and add cleared portable inference to the host golden tests where licensed, share features and reset thresholds and history correctly. Use declared approved asset inputs. FW-048 owns deterministic release packaging.

- **Accept** Both phrases produce distinct events. No detection from stale playback features. Record actual arena, cadence and held-out false accept/reject counts. FW-044 classifies available legacy evidence. FW-057 verifies native dispatch and core load.
- **Verify** Compare per-model held-out clips and near-miss negatives to fork output, then run cold-start phrases in FW-016.
- **Source** `F/main/audio/wake_words/micro_wake_word.cc`, `F/main/audio/wake_words/micro_models/`

### FW-048 · Package wake models, notices and essential offline assets

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-013, FW-014, FW-003 · **Lane** Asset packaging

**Own** `assets/essential/`, `tools/assets/essential/`

Build a deterministic manifest, embed the two approved model payloads and essential eyes/feedback, and validate model format, arena declarations, licenses and packaged size. Keep legacy packs read-only.

- **Accept** Two clean builds have identical essential asset hashes. Bad digest, model version, missing notice or pack overflow fails before release. Both phrases and boot visuals work with the shared assets absent or unreadable.
- **Verify** Run packaging failure fixtures and known-answer model loads. Verify ≤3.5 MiB pilot and offline device run in FW-015/FW-016.
- **Source** `D/MICRO_WAKE_WORD.md`, `D/OWN_STACK_ASSESSMENT.md` (“OTA and assets”)

### FW-055 · Own Wi-Fi, trust bootstrap and HTTPS transport

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-046, FW-050, PR-005 · **Lane** Transport

**Own** `components/net/link/`, `components/net/tls/`, `profiles/tls_trials/`

Implement event-driven Wi-Fi reconnect, certificate/hostname/time checks, shared HTTPS transport and trust-root/credential interfaces. Expose lower-level connection timings and connection-resumption status to WSS.

- **Accept** Reject untrusted clocks, expired certs, host mismatch, plaintext and redirects in synthetic tests. One reconnect task and bounded jitter/backoff. Record full, accepted-resumption and offered/unknown cases separately.
- **Verify** Prebuild both FW-051 variants and check trust and reconnect on each. Run fake link loss, time-sync delay, failure during TLS and stale scheduler callbacks. Confirm real Wi-Fi during FW-047.
- **Source** `F/main/protocols/tls_session_cache.cc`, `B/net_probe.cc`

**Status** Implemented in reduced scope: Wi-Fi link, trusted time, target TLS and the read-only Wi-Fi part of FW-046. Host tests pass, and both target builds passed in hosted CI at `1fee6c9`. See [evidence](evidence/FW-055.md).

### FW-067 · Bind the T25S HAL to the shared core

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-005, FW-007, FW-011, FW-013, FW-055, FW-062 · **Lane** Target HAL

**Own** `main/t25s/`, `components/board_ports/`

Adapt FreeRTOS events, timers, storage, DMA, panel, controls, power, connectivity and S3 wake callbacks to the same ports. Use unavailable responses for BLE and camera until FW-033 and FW-030 register their adapters.

- **Accept** The T25S links the same session, wire, DSP, eyes and playout sources as the sim robot. No duplicated turn logic. ISR boundaries transfer owned block IDs and preserve timestamps.
- **Verify** Compare event and error traces with the host contract tests and inspect includes and allocations. FW-016 and FW-023 qualify the physical path.
- **Source** FW-058 contract and FW-004 target composition.

**Status** Implemented in reduced scope: audio, display, button, clock and network ports, the shared turn and three tasks. Host tests pass, and both target builds passed in hosted CI at `1fee6c9`. One first trial on the robot (`1.0.0-alpha.1`) answered two of four questions, and what changed since then was not tried there. See [evidence](evidence/FW-067.md).

### FW-071 · Run one contract suite against every HAL adapter

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-059, FW-060, FW-061, FW-065, FW-067, FW-070 · **Lane** Target HAL

**Own** `tests/hal_conformance/`

Turn the FW-058 port contracts into one reusable suite that takes any adapter and its profile. Cover loan and return of every slot, one terminal result per operation, cancellation, deadlines, partial progress, generation order and unavailable capabilities.

- **Accept** The same cases pass on the fakes, the sim adapters and the T25S adapters over driver spies. Run storage and clock cases on the target build in FW-065. Every skipped case names a missing capability or a physical-only check. A new board passes this suite before its first bench session.
- **Verify** Seed one broken adapter per rule and require the suite to fail for that rule. FW-016 and FW-023 keep ownership of physical behavior. No added bench time.
- **Source** FW-058 contracts and `tests/FW-058/`.

### FW-056 · Add a local heard-you cue without delaying the answer

**M · 20 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-020, FW-021, FW-014, PR-005 · **Lane** Local feedback

**Own** `components/cues/heard_you/`

Show a brief thinking acknowledgement on authoritative endpoint, locally rendered before any model result. Default to visual. A short audible variant requires separate acoustic and owner acceptance. Compose in FW-015.

- **Accept** Check event order on the sim. PR-019 requires endpoint control receipt to visible cue ≤100 ms median in ≥20 warm short non-tool trials. Zero additional clipped/dirty capture or delayed first answer due to the cue. Cue never counts as audible answer.
- **Verify** Test stale endpoint events, empty turn, cancel, busy display and immediate first PCM. Audition independently in PR-019.
- **Source** New behavior based on D/OWN_STACK_ASSESSMENT.md latency budget

### FW-015 · Compose the target voice path and stress workload

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-010, FW-011, FW-013, FW-014, FW-048, FW-067, FW-056, FW-066, FW-071 · **Lane** Build

**Own** `main/startup/`, `main/voice/`

**Status** Implemented in reduced scope: start order, failures, stop and health. Host tests pass, and both target builds passed in hosted CI at `1fee6c9`. The failure paths on the robot are open, see [evidence](evidence/FW-015.md).

Start pools, UI, controls, capture and wake before radio. Compose the shared voice path, health, diagnostics, self-test and local return. Add a bounded synthetic workload for FW-069 with overlapping TLS, Opus, both detectors, eyes and duplex audio.

- **Accept** Both profiles ≤3.5 MiB. No shared asset writes. Simulated boot milestones and failed-health fallback pass. Keep the workload isolated from household services. No mic upload or persistent migration.
- **Verify** Rehearse warm and cold turns, cues, blocked writes, interrupt, return and driver faults on the sim. Check maps, manifests, stack budgets, FW-065 boot and command dry run. FW-023 confirms speech later.
- **Source** `F/main/main.cc`, `F/main/application.cc`

### FW-069 · Probe concurrent load once

**M · 30 min** · **BENCH-required** · **Bench** 30 min · **Operator** 30 min · **Unattended** 0 min · **Owner** 15 min · **Calendar** 0 min

**Needs** FW-001, FW-015, FW-045, FW-065, FW-066, PR-020 · **Exclusive** bench

**Own** `tests/board/probe/`

Use B1 under the [flash gate](../../mikrobi-server/docs/MIGRATION.md#flash-gate). Run FW-015 against an isolated TLS peer with synthetic audio. Keep A valid and its settings and assets untouched. Exercise the real codec in 24 kHz full duplex while conversation remains half-duplex.

- **Accept** Expect ≥95 KiB free internal at connected idle. Run TLS, Opus, both wake models and eyes together. Expect ≥40 KiB internal minimum under load and ≥32 KiB largest internal DMA throughout. Record both cores over 1 s and 5 s windows, positive idle on core 0 and ≥25% idle on core 1 in steady voice with eyes. Require stable RX/TX with zero missed deadlines, lost blocks, unexplained gaps or underruns.
- **Verify** Stop on a breach, reset, missing signal or 30 min limit. Restore and verify A. Export approved counters only. A negative finding requires an offline reproducer and passing fix before handoff, then verification in FW-016. Never repeat B1. No latency, tuning, parity or release credit.
- **Source** [Execution plan](ARCHITECTURE.md#t25s-execution-plan) and [device scorecard](SCORECARD.md).

## W3 · Household parity on the sim

### FW-024 · Restore controls and power policy

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-020, FW-017 · **Lane** Board

**Own** `components/power/`

**Status** Implemented in reduced scope: volume with a hold of the button, battery display and warning, screen sleep. Host tests and the target build pass, the robot is open, see [evidence](evidence/FW-024.md). Keeping the volume over a restart is built but off until the owner allows writes to the shared settings partition. The warm window and the refusal of updates on low power are left out.

Port battery and charge reporting, physical volume, inactivity dim, button wake and warm-window policy. Preserve voice wake offline.

- **Accept** Brightness and renderer sleep together after five idle minutes. Button and both models resume. Low power blocks updates. No reconnect loop.
- **Verify** Use fake time, simulated charging states and real wake checks in PR-009. Log reconnect cohorts.
- **Source** `B/battery_monitor.cc`, `B/ai_chatbot_t25s.cc`

### FW-026 · Restore earcons and offline errors

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-022, FW-021 · **Lane** Display

**Own** `components/cues/explicit/`

**Status** Implemented without a sound at the start of listening. Host tests pass, the robot is open, see [evidence](evidence/FW-026.md).

Adapt start, end and completion cues, local connectivity errors and quiet policy. Keep automatic resume visual by default.

- **Accept** No cue overlaps speech or leaks into clean history. Distinct error outcomes work offline. Cancel does not drop the next allowed cue.
- **Verify** Review the synthetic event timeline. PR-009 owns the listening test across five wake/resume pairs.
- **Source** `B/earcons.cc`, `D/display-eyes/STATUS_UX_SPEC.md`

### FW-027 · Dispatch typed device operations

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-020, PR-016, SV-023 · **Lane** Control

**Own** `components/tools/registry/`

**Status** Implemented for status and volume, see [evidence](evidence/FW-027.md). Wi-Fi setup and resource leases wait until the build has them.

Register capabilities, deadlines and one-shot results for status, volume, Wi-Fi setup and extension points. Run optional work through resource leases.

- **Accept** Duplicate call executes once. Unknown, stale, unauthorized and late calls fail safely. A stuck job cannot block a turn.
- **Verify** Drive synthetic IDs and deadlines with a fake worker. Inspect handlers on session close.
- **Source** `F/main/mcp_server.cc`, `B/bag_manager.cc`

### FW-077 · Report the volume that the codec has

**S · 15 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-024, FW-027 · **Lane** Control

**Own** `components/board_ports/robot.cpp`

**Status** Implemented on the host, see [evidence](evidence/FW-077.md).

`status` and the answer to `volume` tell the level that the codec has taken, not the one that somebody wants. The screen shows the wish.

- **Accept** While the codec refuses a level by voice or button, `status` keeps the old one. After the recovery it tells the new one.
- **Verify** Run the whole robot on driver spies with a write that fails once, fails for longer than the deadline and recovers, with a button change in between.
- **Source** The review of FW-027.

### FW-078 · Recover from faults in daily use

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-077 · **Lane** Control

**Own** `components/board_ports/robot.cpp`, `components/app/link.cpp`

**Status** Implemented on the host, see [evidence](evidence/FW-078.md). The robot is open.

Notice a codec that stops while the I2S transfer runs, and start the audio again within bounds. Ask a server that refused again, slowly.

- **Accept** The codec comes back without a person and without cutting a reply that may still sound. A dead one shows the error face and is tried slowly. A repaired server needs no restart of the robot and never sees more than one attempt in five minutes.
- **Verify** Run the whole robot on driver spies with one fault, repeated faults, a fault during a reply and a recovery.
- **Source** The known gaps of FW-055 and FW-067.

### FW-079 · Clean up after the review of W3

**S · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-026, FW-078 · **Lane** Quality

**Own** `main/bootstrap/app_main.cpp`, `tools/build/t25s.py`

**Status** Implemented on the host, see [evidence](evidence/FW-079.md). The target build is open.

Remove what the image kept only for a check, and correct the documents.

- **Accept** The image holds no code of the host gates. The check names each portable source that is not in it, for each profile.
- **Verify** Image check with a missing and with an unexpected source. Target build of both profiles.
- **Source** Own work.

### FW-028 · Apply live audio tuning safely

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-027, FW-019, FW-008, SV-033 · **Lane** Control

**Own** `components/tools/tuning/`

**Status** Implemented on the host without persistence, see [evidence](evidence/FW-028.md). The robot is open.

Expose bounded readback, revision and persistence for gain, sensitivity, VAD, NS, wake and encoder options supported by the build.

- **Accept** Invalid or stale requests change nothing. Frame-safe changes apply at boundary. Reopen or reboot settings report pending and preserve safe defaults.
- **Verify** Test extremes, conflicting updates, reboot and rollback. Compare admin readback in PR-009.
- **Source** `B/mic_level.cc`, `F/main/audio/audio_tuning.h`

## W4 · Peripherals, recovery and release preparation

### FW-030 · Lease the GC0308 camera

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-006, FW-027, FW-067 · **Lane** Camera

**Own** `components/camera/driver/`

Implement the camera HAL and lazy QVGA capture, grayscale access and bounded JPEG handoff. Arbitrate preview, provisioning and vision.

- **Accept** One lease only. Refuse fragmented DMA, clean up failed starts and return all frames after interruption.
- **Verify** Inject cancel at each callback and low largest-block cases. Confirm one real frame and recovery during PR-010.
- **Source** `F/main/boards/common/esp_video.cc`, `B/ai_chatbot_t25s.cc`

### FW-031 · Provision with offline Wi-Fi QR

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-030, FW-024, FW-025, FW-046, PR-016 · **Lane** Camera

**Own** `components/provision/`

Port QR parsing, camera decode, local prompts, first setup, saved-network outage and user-requested modes. Test-join before adding a network.

- **Accept** A valid QR restores operation. Two synthetic invalid profiles, timeout and cancel preserve the saved prior connection and leave no private data in output. Provisioning returns its camera lease on every exit.
- **Verify** Run generated nonprivate parser cases, bad join and manual exit. PR-010 owns the supervised real scan without capturing private data.
- **Source** `B/wifi_qr.cc`, `B/wifi_qr_parse.cc`, `B/quirc_LICENSE.txt`, `T/wifi_qr_test/`

### FW-032 · Deliver requested photos

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-030, FW-017, SV-036, PR-016 · **Lane** Radio

**Own** `components/camera/upload/`

Bind one frame to a vision or photo-magic request. Enforce purpose, byte cap, expiry, TLS and deletion.

- **Accept** A single grant yields at most one upload. Oversize, disconnect and revoked requests release lease and image.
- **Verify** Run a synthetic JPEG test with SV-036 and inspect buffer release counters.
- **Source** `F/main/boards/common/esp_video.cc`, `B/bag_magic.cc`

### FW-033 · Port the BLE transport

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-027, FW-006, FW-067 · **Lane** Bag

**Own** `components/bag/ble/`

Implement the BLE HAL for scan, connect, negotiation, chunk, acknowledgement, disconnect and complete NimBLE teardown under one owner.

- **Accept** A lost acknowledgement or disconnect wakes the job by deadline. No overlapping bulk scan and voice start. Report throughput and heap recovered.
- **Verify** Replay protocol frames and forced disconnect. Measure with the existing bag in PR-010.
- **Source** `B/bag_manager.cc`

### FW-034 · Restore named bag controls

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-033 · **Lane** Bag

**Own** `components/bag/commands/`

Implement selection, naming, list, status, brightness and playback. FW-054 owns playlist, contents and removal.

- **Accept** Ambiguous selection asks for clarification. Wrong claim denied and duplicate physical command suppressed. Settings readback matches requested named device.
- **Verify** Use two synthetic bags, mixed geometry and a denied claim. Check a reversible operation on the actual bag in PR-010.
- **Source** `B/bag_manager.cc`, `B/bag_magic.cc`

### FW-054 · Preserve bag playlists and destructive-operation readback

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-034, SV-037 · **Lane** Bag playlists

**Own** `components/bag/playlist/`

Split playlist reconciliation, reserved slot rules, contents and animation removal from basic bag controls. Use the same lease and operation IDs.

- **Accept** Zero reserved-slot writes. An ambiguous removal or lost acknowledgement is reconciled by actual readback before another mutation. Wrong device claim denied.
- **Verify** Replay two bag fixtures with reordered results and mismatched resource IDs. Verify on the physical bag in PR-010.
- **Source** `B/bag_manager.cc`, `B/bag_magic.cc`

### FW-035 · Resume one cloud bag job

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-033, FW-032, SV-059, PR-016 · **Lane** Radio

**Own** `components/bag/jobs/`

Download approved assets, persist checkpoints, defer upload until idle and reconcile resource ID, lease and playlist. Report completion once.

- **Accept** Second generation refused while busy. Mid-transfer abort or restart never falsely reports success, overwrites reserved slots or duplicates notification.
- **Verify** Use SV-038 job fixtures with interrupted fetch, stale lease and reconnect. Verify the simulated readback before done. PR-010 checks the real bag.
- **Source** `B/bag_magic.cc`, `D/BAG_CLOUD_PLAN.md`

### FW-036 · Restore local transit scheduling

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-027, FW-025, FW-008, SV-035, PR-016 · **Lane** Control

**Own** `components/schedule/`

Port four local entries, Budapest clock rules, idle-only triggers, remote editing and expiring eyes line. Preserve one-shot semantics.

- **Accept** Duplicate minute, DST repeat, busy window and missing time never cause duplicate announcements. Stale line dims and clears by expiry.
- **Verify** Replay fake clocks across midnight and DST. Edit an active slot, simulate a scheduled run in FW-037 and confirm on device in PR-010.
- **Source** `B/schedule.cc`, `D/MENETREND_PROACTIVE_FIRMWARE.md`

### FW-037 · Integrate peripherals on the sim robot

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** SV-034, FW-031, FW-034, FW-035, FW-036, FW-054, SV-039, SV-040 · **Lane** Feature integration

**Own** `main/features/`

Compose optional job owners on both targets. Run the journey and lease-fault matrix on the Mac with synthetic frames, QR, clock, radio, cloud and bag peers or cleared numeric event replays.

- **Accept** Require success and timeout/denial for camera, provisioning, bag and transit. Inject ten wakes under load, disconnects, lost ACKs, expiry and restart. All leases return. No silent loss, duplicate effect or readback mismatch.
- **Verify** Check network restoration, resumed delivery and spoken/display agreement. Repeat with physical peripherals in PR-010 and real BLE contention in FW-052.
- **Source** `D/OSSZEFOGLALO.md`, `D/MENETREND_PROACTIVE_FIRMWARE.md`

### FW-038 · Stage authenticated inactive-slot updates

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-009, FW-017, FW-024, SV-043, PR-016 · **Lane** Recovery

**Own** `components/update/download/`

Fetch pinned release metadata and artifact in maintenance. Check size, target, integrity, local power and availability of an older reader before selection.

- **Accept** Active image and selection unchanged after wrong board, oversized, truncated, corrupt or incompatible manifest download. No update starts under speech. Full restart of an interrupted download works without reusing partial bytes.
- **Verify** Interrupt every write boundary with fake flash and SV-043 fixtures. Exercise selection, crash and undo via FW-065. Review cache-off call graph.
- **Source** `F/main/ota.cc`, `B/partitions.csv`

**Status** Partly done: logic and host tests, not wired and no target adapter, see [evidence](evidence/FW-038.md).

### FW-039 · Keep resources readable across A/B

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-008, FW-048, FW-025, FW-031, FW-045, FW-037, FW-038, FW-066 · **Lane** Build

**Own** `components/update/assets/`, `assets/packs/`, `profiles/release/`

Bind each app to a compatible asset pack, with redundant metadata, embedded fallback and old-reader checks. Build optional resources with notices and keep legacy resources unchanged until the transition is proven.

- **Accept** Two ≤3 MiB banks only when proven safe. Interrupted publish preserves prior mapping. No shared rewrite if old reader or capacity check fails.
- **Verify** Run interrupted staging, corrupted manifest, previous app and immutable fallback combinations. Prebuild all approved variants, both native images and return manifests. Rehearse power, boot, churn, pack and slot faults on the Mac. Pass FW-065, FW-066 and FW-010 dry runs for the complete feature set.
- **Source** `F/main/assets.cc`, `B/partitions.csv`

## W5 · Device selection and parity

### FW-016 · Qualify local boot and failed-health return

**M · 35 min** · **BENCH-required** · **Bench** 75 min · **Operator** 60 min · **Unattended** 15 min · **Owner** 15 min · **Calendar** 0 min

**Needs** FW-015, FW-066, PR-003, PR-024, FW-039, FW-069 · **Exclusive** bench

**Own** `tests/board/local/`

Verify any FW-069 corrections first. Under owner control prove pending boot, local readiness and return to the fork. Measure offline reset, feedback, detection and microphone service.

- **Accept** Ten resets in each known-network and service-unreachable controlled cohort meet ≤1 s visual and ≤2.5 s local wake in all ten. Verify both phrases across trials and ≥25% faster matched local-ready median than M0. Failed health or pre-confirm reset returns to the known-good fork. Zero lost normal RX blocks.
- **Verify** Use MIGRATION slot procedure, both wake phrases and a disconnected server. Re-run a legacy turn after undo.
- **Source** `B/partitions.csv`, `D/FW_PERF_REVIEW.md`

### FW-057 · Verify S3 wake optimization on the native pilot

**M · 30 min** · **BENCH-required** · **Bench** 90 min · **Operator** 15 min · **Unattended** 75 min · **Owner** 10 min · **Calendar** ≥60 min within bench

**Needs** FW-016, FW-044, FW-048 · **Exclusive** bench

**Own** `tests/board/wake_native/`

Repeat the dispatch and CPU checks on the actual independent build and compare the two model profiles with the legacy baseline where available.

- **Accept** Confirm the actual optimized path for each supported hot op or document the reference fallback and rationale. Report native load and cadence by model with measured idle and ISR load. Both models meet the scorecard quality gate and CPU probes avoid missed audio deadlines.
- **Verify** Check runtime or map-plus-dispatch evidence and equivalent model outputs against FW-044's C/reference results. Keep missing historical diagnostics explicit. Include ≥1 h of negative playback.
- **Source** FW-044 evidence and `D/OWN_STACK_ASSESSMENT.md` (“CPU evidence and gaps”)

### FW-047 · Prove Wi-Fi and identity across migration

**M · 30 min** · **BENCH-required** · **Bench** 45 min · **Operator** 45 min · **Unattended** 0 min · **Owner** 20 min · **Calendar** 0 min

**Needs** FW-046, FW-017, FW-018, FW-016, FW-057, FW-055, SV-063, SV-061, PR-024 · **Exclusive** bench

**Own** `tests/board/provisioning_transition/`

Use a provisioning/hello smoke profile on the real device to run approved saved-network continuity and native credential provisioning. Exercise missing settings, revoked native identity and owner-held re-enrollment. Verify old auth and network on local rollback.

- **Accept** Native and fork each reconnect with the expected credential scope. Wrong or revoked native credential denies admission. Supported recovery restores it. A reset during settings promotion leaves usable old settings. The owner observes any fallback network recovery. PR-010 confirms FW-031 on device.
- **Verify** Check FW-046 results, then one real promotion, one interrupted promotion, one fork rollback and one recovery under approved provisioning. Record outcome flags and timing only.
- **Source** `F/main/ota.cc`, `F/main/settings.cc`, `D/HANDOFF.md`

### FW-023 · Confirm native speech on the T25S

**M · 40 min** · **BENCH-required** · **Bench** 30 min · **Operator** 15 min · **Unattended** 15 min · **Owner** 15 min · **Calendar** 0 min

**Needs** FW-015, FW-016, FW-017, FW-020, FW-021, FW-022, FW-047, FW-056, SV-063, PR-017, FW-067 · **Exclusive** bench

**Own** `tests/board/voice/`

Repeat the integrated FW-015 exchange on the prebuilt feature image. Check powered wake, cold reconnect, manual stop and blocked writer against the isolated Pi candidate from PR-024.

- **Accept** Ten consecutive warm turns complete, zero RX loss, no stale playback and one clean cold recovery. Fallback image stays usable. Emit the markers for the wake/visual/resume and local cue gates.
- **Verify** With owner run board traces, one interrupted call and a return drill. Export numeric evidence for PR-008.
- **Source** New integration, `D/OWN_STACK_ASSESSMENT.md` lines 615–703

### FW-051 · Select TLS hardware acceleration using paired measurements

**M · 45 min** · **BENCH-required** · **Bench** 75 min · **Operator** 15 min · **Unattended** 60 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-023, FW-055 · **Exclusive** bench

**Own** `tests/board/tls/`

Check FW-055 results and use only prequalified profiles. Compare the legacy software AES/external-buffer configuration to SDK hardware AES, SHA and RSA when the negotiated stack uses them. Keep peer, certificate chain, cipher policy, clock, buffer settings and network cohort fixed. Use stock SDK implementations with no custom crypto.

- **Accept** Nominate acceleration only with ≥10% lower median TLS CPU per full handshake or ≥10% lower TLS handshake p95, other metric no worse than 105% of software, zero validation/correctness regressions and passing idle and voice floors. Require FW-052 confirmation of all mixed BLE floors before release enablement. Otherwise keep software AES and record the measured reason. Hardware-path evidence required for any accelerator claimed.
- **Verify** Alternate matched blocks totaling ≥30 full and ≥30 confirmed-resumed handshakes per variant when supported. Batch by prebuilt profile without reflashing per sample. Measure DNS/TCP/TLS/upgrade separately, TLS task CPU, handshake energy where available, internal minimum and largest DMA. Repeat chosen profile in FW-052 with active BLE. Classify ticket offers separately.
- **Source** `B/config.json`, `F/sdkconfig`, `D/OWN_STACK_ASSESSMENT.md` (“TLS, Wi-Fi and BLE”)

### FW-029 · Qualify the speech memory profile

**M · 35 min** · **BENCH-required** · **Bench** 60 min · **Operator** 15 min · **Unattended** 45 min · **Owner** 10 min · **Calendar** 0 min

**Needs** PR-008, FW-024, FW-025, FW-026, FW-028, FW-057 · **Exclusive** bench

**Own** `tests/board/memory/`

Compare full-size internal and PSRAM Opus stacks, frontend variants and capped eyes. Select the least costly passing profile.

- **Accept** Connected idle ≥95 KiB free internal and ≥32 KiB largest internal DMA. Voice ≥40 KiB free internal and ≥32 KiB largest DMA. Core 1 idle ≥25% in steady voice with eyes enabled. Zero cache faults or missed deadlines. FW-052 proves the BLE cohort.
- **Verify** Run matched idle, speech, cancel, decoder reopen and flash-quiescence tests. Record task placement, stack lows and CPU deltas.
- **Source** `F/main/audio/audio_service.cc`, `D/FW_PERF_REVIEW.md`

### FW-052 · Qualify memory through conversation and bag BLE handoff

**M · 35 min** · **BENCH-required** · **Bench** 60 min · **Operator** 60 min · **Unattended** 0 min · **Owner** 15 min · **Calendar** 0 min

**Needs** FW-037, FW-051, FW-054, FW-029, PR-009 · **Exclusive** bench

**Own** `tests/board/ble_voice/`

Verify bag readback, start a real BLE transfer and wake during activity. Pause bulk work at a checkpoint during voice, then resume the same resource. Return any policy defect to FW-006 offline.

- **Accept** Across ≥20 real handoffs, meet ≥95 KiB connected-idle internal, ≥40 KiB mixed internal low-water and ≥32 KiB largest internal DMA at idle and across the mixed run. Zero lost capture blocks, unexplained underruns or leaked leases. Report BLE activity and refusals.
- **Verify** Measure from pre-lease through reconnect/cleanup with release counters. Verify rejected unsafe simultaneous jobs and repeat chosen TLS profile under load. A run without active BLE at wake does not count.
- **Source** `D/OSSZEFOGLALO.md`, `B/bag_manager.cc`

## W6 · Release qualification and rescue

### FW-040 · Demonstrate two independent builds

**M · 30 min** · **BENCH-required** · **Bench** 45 min · **Operator** 45 min · **Unattended** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** PR-010, FW-038, FW-039, SV-043, PR-025 · **Exclusive** bench

**Own** `tests/board/recovery/`

Use the sanctioned app-only path to replace the remaining legacy slot for a temporary qualification window after PR-025 and FW-038/FW-039 pass. Run nominal alternating boots. FW-053 owns interrupted OTA and explicit rollback faults.

- **Accept** Two independent compatible Mikrobi builds alternate successfully, each starts offline, accepts both wake phrases across runs and completes a native turn. Owner-held legacy rescue preserved.
- **Verify** Keep household production on A. Observe selected slot before and after each trial. Verify local wake, conversation and preserved settings after undo.
- **Source** `B/partitions.csv`, `D/OWN_STACK_ASSESSMENT.md` lines 846–877

### FW-053 · Exercise interrupted OTA, pack publish and post-confirm undo

**M · 40 min** · **BENCH-required** · **Bench** 90 min · **Operator** 90 min · **Unattended** 0 min · **Owner** 20 min · **Calendar** 0 min

**Needs** FW-040, FW-039, FW-046, FW-048 · **Exclusive** bench

**Own** `tests/board/update_faults/`

Split fault injection from the nominal two-slot install. Test interruption during app fetch and pack publish, failed pending boot and explicit undo after a confirmed regression.

- **Accept** Each fault leaves at least one bootable compatible app and resource set, no provisioning loss or NVS erase and a normal voice turn after restoration. Verify staged pack/manifest versions and settings readback after changing a supported setting, then reversing it via the prior reader's supported controls.
- **Verify** Check FW-038 and FW-039 fault evidence for every write boundary. Inject selected owner-approved resets on the board. Include approved physical power-loss points during OTA. Exercise the old reader and immutable fallback. Verify both native builds before the window closes. Keep the confirmed pair for PR-012 within B4. On interruption restore A and require fresh approval.
- **Source** `B/partitions.csv`, `F/main/assets.cc`, `F/main/ota.cc`

### FW-041 · Stress memory and interruption

**M · 30 min** · **BENCH-required** · **Bench** 90 min · **Operator** 30 min · **Unattended** 60 min · **Owner** 10 min · **Calendar** ≥60 min within bench

**Needs** FW-053, FW-029, FW-052 · **Exclusive** bench

**Own** `tests/board/churn/`

Run at least 100 mixed cycles over at least 60 minutes with reconnect, cancelled playback, QR and concurrent demand for conversation, BLE, camera and OTA. Verify each permitted overlap and required denial or queue deferral. Automate the safe cycle set. Supervise network drop and server stall injection, any actual writes and physical effects.

- **Accept** Over 100 mixed cycles zero crashes, lost nominal blocks, leaked leases or unexplained underruns. Idle ≥95 KiB, mixed low-water ≥40 KiB and largest internal DMA ≥32 KiB under the required voice/BLE cohort. Warmed free-memory drift ≤5% without downward trend.
- **Verify** Record FreeRTOS task-switch and run-time trace, heap and stack watermarks, and worst core utilization. Apply the [stress gates](QUALITY.md#embedded-stress-and-release-evidence) and repeat the worst case with release counters.
- **Source** `D/FW_PERF_REVIEW.md`, `B/dev_console.cc`

### FW-042 · Select battery policy and release build

**M · 40 min** · **BENCH-required** · **Bench** 75 min · **Operator** 30 min · **Unattended** 45 min · **Owner** 20 min · **Calendar** 0 min

**Needs** FW-041 · **Exclusive** bench

**Own** `tests/board/power/`

Use FW-039 prebuilt profiles and simulated clock results. Compare short warm windows, dim idle and cold connect. Freeze the smallest fully featured passing build and its reversible settings.

- **Accept** Document energy and cold p95 for 30/60/120 s windows. Select an owner-approved profile preserving both wake words, ≤3.5 MiB package, memory/audio/boot floors and no developer REPL.
- **Verify** Repeat controlled power and boot tests. Check map, approved dependencies and packaged manifest. Flag unavailable current measurements. If the selection changes the tested pair, repeat affected release checks including churn before promotion.
- **Source** `B/battery_monitor.cc`, `D/OWN_STACK_ASSESSMENT.md` lines 816–846

## W7 · Cutover, daily use and acceptance

### FW-043 · Audit daily-use device evidence

**M · 25 min** · **BENCH-required** · **Bench** 90 min · **Operator** 45 min · **Unattended** 45 min · **Owner** 15 min · **Calendar** 0 min

**Needs** PR-026, FW-042 · **Exclusive** bench

**Own** `tests/evidence/release/`

After PR-026 collect numeric counters and repeat release boot, latency, memory, CPU and offline recovery checks with the owner.

- **Accept** Every firmware scorecard row and applicable shared release gate passes on the observed pair. No unexplained reset, rollback or skipped task. Both slots and resource versions documented.
- **Verify** Compare matched runs with PR-002 and reconcile owner-observed failures with boot and turn counts.
- **Source** New release gate based on `D/FW_PERF_REVIEW.md`
