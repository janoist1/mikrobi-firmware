# Firmware work breakdown

**68 firmware tasks** · 42 h 20 min of agent effort. [Device calendar](SCHEDULE.md) · [Server and shared tasks](../../mikrobi-server/docs/TASKS.md) · [Protocol](../../mikrobi-server/docs/PROTOCOL.md) · [Measurement and rollback](../../mikrobi-server/docs/MIGRATION.md).

## How to take one task

Use the [joint booking](../../mikrobi-server/docs/SCHEDULE.md#parallel-sessions) for wave order and the **Needs** list for hard dependencies across lanes. Claim the task, paths, build revisions and shared protocol revision (proposed `v1.0-draft3`, frozen by PR-005) before editing. W0 freezes measurement rules. M0 is the physical reference dataset collected in W2. A wave exit requires its scorecard evidence.

Each estimate covers one AI coding session including tests and handoff. **S** ≤15 min, **M** >15–45 min, **L** >45–120 min. Split any larger work before starting. **Bench** reserves the single T25S for flashing, measurement or recovery. **Owner** covers decisions, review, approvals and listening. **Calendar** shows minimum elapsed waits or dedicated service windows. Zero means no separate allocation. Owner time can overlap a trial. Never add a timed cohort inside a bench slot twice. Routine build time and setup allowances are in the schedule.

**SIM-only** means no physical robot in this task, including documentation, host tests, cross-builds and packaging. Named hardware checks in later tasks stay open. PR-023, PR-024 and PR-018 use simulated clients and require separate live approval. **BENCH-required** needs the physical robot. PR-026 uses it in daily service without tying up a test slot. **Both** requires offline checks and real hardware in the same task. Reserve the [operator window](../../mikrobi-server/docs/SCHEDULE.md#robot-reservations) separately. A reservation grants no authority to act.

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

Feed the audio HAL from a host sound card or deterministic synthetic WAV source. Send playout to the speaker or a test sink. Convert host format at the boundary, preserve the core sample timeline and stream private input only in memory.

- **Accept** No default mic access. File mode runs unattended without sound hardware. Fixed 10 ms blocks, short reads, silence, backpressure, underrun and final drain have deterministic counts. Only synthetic tests may create disposable output WAVs.
- **Verify** Run tone and impulse playback, loopback and partial EOF tests at two host rates. Confirm cancel clears queued output. PR-023 owns the interactive check.
- **Source** FW-058 audio interfaces and the firmware audio path.

### FW-060 · Show eyes and accept keyboard controls

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-003 · **Lane** Host UI

**Own** `host/desktop/`

Render the shared pixel buffer in a desktop window on macOS and Linux using a reviewed SDL backend. Map keyboard press, hold and release to physical button events. Provide a headless framebuffer sink.

- **Accept** Start, stop, abort and volume produce the same events in a script and the window. Closing the window drains resources. Presentation stalls never block audio.
- **Verify** Compare deterministic frame digests across sinks at fixed virtual times. Exercise key repeat and dropped frames. FW-025 owns the reference comparison.
- **Source** B/eyes_host.cc and the reported 32,665-frame parity run. Verify reuse rights first.

### FW-061 · Provide host sockets, clocks, files and peripheral doubles

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-003 · **Lane** Host HAL

**Own** `host/platform/`

Implement normal sockets with validated TLS, isolated per-robot temporary files and monotonic real or stepped clocks. Inject button, power, wake, BLE and camera events and synthetic frames through the HAL.

- **Accept** A restarted simulated device reads only its own synthetic settings. Host identity is injected separately. Denied leases, delayed callbacks, disconnects, clock jumps and failed storage commits are reproducible.
- **Verify** Use a local trusted test endpoint and two separate roots, simulate resource failures and verify no reads from device configuration or home directories.
- **Source** FW-058 ports and [host scenarios](ARCHITECTURE.md#sim-robot).

### FW-050 · Create firmware host and bench harness entry points

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-002, PR-002 · **Lane** Test harness

**Own** `tests/harness/`, `tools/bench/`

Provide scripted HAL test doubles for monotonic time, I2S, flash, radio and peer faults and a filtered bench runner. Separate hardware preflight, manual authorization and diagnostic capture. Pin synthetic test fixture revisions.

- **Accept** Harness reproduces a wrap, missed block, reset, slow writer and interrupt-at-write with exact expected outcomes. Bench dry run prints only allowlisted metrics and never changes the device.
- **Verify** Check exact counters, timeout determinism and refusal without approved target. Feed numeric records through PR-002. FW-007 supplies the target records later.
- **Source** `T/robot_cmd.py`, `B/dev_console.cc`

### FW-049 · Gate portable builds and sim regressions in CI

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-050, PR-005 · **Lane** CI

**Own** `.github/workflows/ci.yml`, `tools/ci.sh`, `tools/gates/`, gate configuration and smoke targets.

**Status** Host gate infrastructure delivered early by owner request. FW-058, FW-050 and PR-005 remain prerequisites for the real core, harness and wire checks. Replace the smoke source manifest and register the headless, golden, conformance and stack suites as their owners land them. FW-066 enables the target job and freezes per-profile map ceilings. Hosted runs and different-model approval remain open. [Gate proof](quality/GATE_PROOF.md)

Run the locked [host quality commands](QUALITY.md#required-ci-on-every-commit), including the CMake/CTest sanitizer matrix, static analysis and dependency allow-list. Register FW-068 stack checks when available. Register the FW-062 headless scenario, FW-063 golden audio and PR-017 conformance jobs as required when their runners land. FW-066 owns the IDF matrix.

- **Accept** Both hosts build from clean inputs without IDF. CI fails on a seeded bad format, defect, crossing a declared layer and >600 physical lines of authored production source. Reviewed generated/vendor files have their own manifest. No flash, serial, network credential or publication path.
- **Verify** Run CI commands locally and on the authorized CI runner when available. Archive numeric size, notices and test results. Require successful CI evidence before PR-017 and release.
- **Source** New CI, using FW-058 host build definitions

## W1 · Hungarian conversation on the sim robot

### FW-012 · Condition one microphone stream

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-006, FW-050 · **Lane** DSP

**Own** `components/dsp/`

In the portable core implement one 24-to-16 kHz conversion, static gain, clipping meter, a VAD interface and a selectable reference front end for quality comparison.

- **Accept** Ten seconds of steady input yields 160,000 mono samples after accounted delay. Pauses, clipping and dropped blocks are observable.
- **Verify** Use calibrated tone, silence, quiet speech and discontinuity vectors. Check 10 ms alignment and fake front-end backlog. FW-029 measures vendor behavior.
- **Source** `F/main/audio/engines/afe_audio_engine.cc`, `B/mic_level.cc`

### FW-014 · Draw local readiness and wake feedback

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-058, FW-006 · **Lane** Display

**Own** `components/ui/boot/`

Draw local eyes and status through the display HAL with bounded flush requests. Distinguish frame presentation from actual panel visibility.

- **Accept** Offline boot, wake and failure are distinct. A delayed fake flush drops a visual frame without blocking the audio owner.
- **Verify** Check frame snapshots, queue depths and flush timing. Confirm panel output on the pilot.
- **Source** `B/eyes_display.cc`, `B/eyes_raster.cc`

### FW-018 · Parse and emit Mikrobi v1

**M · 40 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** PR-005, PR-028, FW-006 · **Lane** Wire

**Own** `components/wire/`

Implement directional hello, bounded JSON, sample counters, binary header and strict stream checks. Validate the C++ binding against the pinned PR-028 schema. Consume shared vectors without editing them.

- **Accept** All mandatory vectors pass. Reject wrong kind, length, direction, sample count, wrap and unnegotiated overlap before decode. Version downgrade, resume and terminal event rules match PR-005.
- **Verify** Encode and decode the PR-005 fixtures for SV-020, including a 20 ms uplink and 60 ms downlink.
- **Source** New design from PROTOCOL, `F/main/protocols/protocol.h` for comparison

### FW-017 · Keep a bounded WSS session warm

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-061, FW-018, PR-005 · **Lane** Radio

**Own** `components/net/wss/`

Build a portable async WSS owner with keepalive, hello deadline, one ordered writer and reserved controls on the network HAL. Use FW-061 sockets now and FW-055 on the T25S. Track ready vs cold connection.

- **Accept** Handshake stays outside media tasks. Normal 250 ms blocked media-write deadline fences the socket. An abort interrupts the blocked transport within the shared 100 ms local deadline. Denials do not cause retry storms. Count full vs confirmed-resumed handshakes separately.
- **Verify** Run timeout, failed validation, delayed pong and power-save restoration tests with a simulated peer.
- **Source** `F/main/protocols/websocket_protocol.cc`, `B/net_probe.cc`

### FW-019 · Own Opus and its fixed queues

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-012, FW-006, PR-005 · **Lane** Audio

**Own** `components/opus/`

Use the portable audio HAL for bounded encode and decode, VBR cap, reset and priority by playout occupancy. Instrument codec CPU, age, bursts and stack.

- **Accept** 20/60 ms profiles round-trip at exact directional counts, optional 40 ms measured. Steady state allocates nothing per frame. Invalid packets leave epoch clean.
- **Verify** Decode reference signals across profiles, flood each queue, test short final packet and repeated reopen. Compare Audio and VoIP.
- **Source** `F/main/audio/audio_service.cc`, `B/mic_level.cc`

### FW-020 · Control half-duplex turns

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-018, FW-058 · **Lane** Control

**Own** `components/session/state/`

Implement event transitions, greeting vs ordinary capture, turn/stream fencing, button abort, resume and independent cloud status.

- **Accept** Duplicate closes and late callbacks cannot play prior PCM or reopen listening. Cancellation invalidates IDs and stops local media within 100 ms of local receipt or detection, including crossed cancels and wedged writes. Reject overlapping capture and playback.
- **Verify** Replay transition permutations including abort during buffering, network loss and immediate button retry.
- **Source** `F/main/device_state_machine.cc`, `F/main/application.cc`

### FW-021 · Open clean capture immediately

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-012, FW-058, FW-006 · **Lane** DSP

**Own** `components/audio/history/`

Use a 500 ms ring with explicit playback contamination, acoustic tail cutoff and one ordered pre-roll cursor. Use injected wake events and visual-only automatic resume. FW-013 later supplies detector events on target.

- **Accept** Ring ≤16,000 B, no duplicate or dirty samples. A prefix that expires gives an explicit retry. In PR-008 meet listen-resume → first ordinary write and tail → clean capture ≤100 ms medians, with no clipped prefix.
- **Verify** Replay near-tail consonants, long cold connect, wrap and clipped input. Measure actual acoustic tail during PR-008.
- **Source** `F/main/application.cc`, `F/main/audio/wake_words/wake_word_audio_cache.cc`

### FW-022 · Prime and drain playback

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-019, FW-018 · **Lane** Audio

**Own** `components/audio/playout/`

Implement adaptive watermark, stream fencing, drain and played-sample reporting. Bound priming independently of DMA capacity.

- **Accept** At 20 ms prime two packets normally, cap at 12 and handle a single-frame answer. Cancel mutes/drops stale playback within 100 ms of local receipt/detection and resets decoder state. Acknowledge actual played samples and stream ID.
- **Verify** Simulate jitter, expired stream, blocked control, short story and delayed TX completion. Assert queue and drain order.
- **Source** `F/main/audio/audio_service.cc`, `F/main/application.cc`

### FW-025 · Port expressive eyes and captions

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-014, FW-020 · **Lane** Display

**Own** `components/ui/eyes/`

Port state, engine and raster to the shared C++ core. Drive emotions, sleep, thinking, buffering, error and job badge from events. Reserve the transit line.

- **Accept** Compare every required state on the host. PR-008/PR-009 later require visible wake acknowledgement ≤50 ms median on an awake panel. A slow display sink never blocks capture. Record redraw age and drop counts.
- **Verify** Reproduce the 32,665-frame host parity comparison with approved deterministic state inputs and frame hashes. Review any intended differences. FW-029 checks panel contention with active eyes.
- **Source** `B/eyes_engine.cc`, `B/eyes_raster.cc`, `B/eyes_state.cc`, `D/display-eyes/`

### FW-062 · Compose the interactive and headless sim robot

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-059, FW-060, FW-061, FW-017, FW-020, FW-021, FW-022, FW-025, FW-050 · **Lane** Sim integration

**Own** `host/app/`

Link one portable session, media, wake-event and eyes implementation to the host HAL. Support interactive sound, scripted WAV and no-window modes with selectable loopback server and scenario seed.

- **Accept** Both platforms open a v1 socket, listen, drain and resume against a synthetic peer, then stop cleanly on cancel or disconnect. A scripted wake is labeled and conveys no detector evidence.
- **Verify** Replay a two-turn scenario twice with virtual time and compare ordered events and samples. Repeat in real time. PR-023 proves actual Hungarian dialogue.
- **Source** FW-058 build manifest and PR-005 vectors.

### FW-063 · Gate golden audio on both hosts

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-062, FW-012, FW-019, PR-002 · **Lane** Audio regression

**Own** `tests/golden_audio/`, `tools/golden_audio/`

Version the synthetic corpus generator, expected numeric outcomes, thresholds and private runner interface. Check resampling, gain, VAD, history, Opus trim, playout and wake-event alignment. Add eligible model comparisons after FW-013.

- **Accept** Exact sample counts, packet order, no dirty pre-roll and no stale PCM. Pin tolerances per signal and detector before runs. A one-block shift, dropped consonant or stale tail fails. Baseline changes require review.
- **Verify** Run in required CI on generated WAVs. Separately allow the owner to run cleared robot-mic cases in place on an isolated private runner. Report only aggregate numbers, distinguish unavailable private coverage and never upload clips or expected speech.
- **Source** Owner-reported D/samples/ inventory and [fixture policy](ARCHITECTURE.md#sim-robot).

### FW-064 · Launch N headless robots

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-062 · **Lane** Sim fleet

**Own** `host/fleet/`

Orchestrate N isolated instances of the actual sim robot against one selected v1 server. Assign deterministic scenarios, distinct test principals, files, clocks, seeds and bounded resources. Use real-time pacing for load.

- **Accept** Run N=1 and N=4 across two synthetic households. Overlapping local IDs, cancellation, a slow reader and reconnect on one peer leave the others unchanged. Report per-peer counts and runner saturation.
- **Verify** Compare one versus many, repeat seeded faults and check all processes, files and sockets close. Supply the launcher to SV-064, SV-034 and SV-046.
- **Source** Server [mixed-load gate](../../mikrobi-server/docs/SCORECARD.md).

### FW-068 · Prepare stack and linker-map budget checks

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-049, FW-050, FW-062 · **Lane** Resource checks

**Own** `tools/resource_budget/`

Exercise stack high-water checks on host workers. Prepare linker-map accounting, baseline ceilings and synthetic fixtures for the W2 ESP32-S3 profiles. Extend the FW-050 scenario through its test interfaces with concurrent conversation, BLE, camera and OTA demand, using doubles for missing capabilities.

- **Accept** Host runs report peak stack use and pass the slack gate in [QUALITY](QUALITY.md). Synthetic maps report internal physical usage, DRAM and IRAM without double-counting aliases. Flash and PSRAM stay separate. FW-066 owns target workflow integration and freezes real per-profile byte ceilings in W2.
- **Verify** Deliberately exceed a host stack budget and each synthetic map ceiling. Reject missing section accounting and exercise policy denials and recovery through fake network, server and flash faults.
- **Source** [Firmware quality gates](QUALITY.md#required-ci-on-every-commit).

## W2 · T25S builds and the M0 reference

### FW-001 · Identify the running image and recovery path

**S · 15 min** · **BENCH-required** · **Bench** 30 min · **Owner** 10 min · **Calendar** 0 min

**Needs** PR-023 · **Exclusive** bench

**Own** `docs/bench/identity.md`

With the owner inventory app build, slot, bootloader rollback capability, partition geometry, SDK, model revisions and available local rescue path. Resolve board source drift.

- **Accept** Document app/bootloader/partition evidence, active slot, verified owner-held archived legacy binary, matching add-on and assets and identified operator recovery procedure. Unknowns block writes and go to FW-045. Stock is dispensable.
- **Verify** Compare allowlisted boot metadata with maps and B versus installed board. Check rescue artifact availability without reading private storage.
- **Source** `B/partitions.csv`, `T/fw/setup_board.sh`, `D/HANDOFF.md`

### FW-044 · Profile legacy S3 wake kernel dispatch

**M · 25 min** · **Both** · **Bench** 30 min · **Owner** 5 min · **Calendar** 0 min

**Needs** FW-001, FW-002, FW-003, PR-002 · **Exclusive** bench

**Own** `tests/board/wake_profile/`

Check legacy `CONFIG_NN_OPTIMIZED=y` and `CONFIG_ESP_TFLITE_MICRO_USE_ESP_NN=y` as configuration evidence. Identify actual kernels in the pinned legacy reference with the link map, resolver registration and existing counters where available. Measure both models and front-end load with matching approved input.

- **Accept** Produce per-op optimized/reference classifications and cycle counts where observable. Mark missing historical measurements unavailable. Report the front end, each model, worker migrations and total percent of one core with 1 s and 5 s runtime windows. Quantify the difference from the ~24% estimate and probe overhead. A config flag alone cannot close the CPU gate.
- **Verify** Collect ≥10 windows of each size at fixed clock and cadence. Separate blocking and preemption from task CPU. Cross-check optimized outputs with the C/reference kernels. Use only existing read-only diagnostics. Do not patch or replace the reference. Require actual native dispatch proof in FW-057.
- **Source** `F/sdkconfig`, `F/main/audio/wake_words/micro_wake_word.cc`, `D/OWN_STACK_ASSESSMENT.md` (“CPU evidence and gaps”)

### FW-004 · Establish a reproducible T25S target

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** PR-023, FW-001, FW-003, FW-058 · **Lane** Build

**Own** `profiles/base/`, `CMakeLists.txt`, `tools/build/`, `main/CMakeLists.txt`, `main/bootstrap/`, `idf_component.yml`, `dependencies.lock`

Consume the FW-058 core list. Pin IDF, compiler, components, exact target and two distinct output profiles. Supply build-only entry points, local CMake registration and an image/map manifest. Read installed layout from FW-001. FW-045 owns install tooling.

- **Accept** Two clean builds per profile produce identical app and layout digests, with map and toolchain manifest. Keep per-device inputs and write commands outside the build. Strip reproducibility-sensitive timestamps or derive them from pinned inputs.
- **Verify** Run two clean local builds in independent output trees. Compare sizes, SDK revision and partition definitions.
- **Source** `T/fw/build_host.sh`, `F/CMakeLists.txt`, `B/partitions.csv`

### FW-005 · Bring up rails, display and controls

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004 · **Lane** Board

**Own** `components/board/`

Adapt reviewed pin and rail timing, I²C serialization, LCD strip, button and amplifier-safe defaults. Expose a minimal offline boot indication.

- **Accept** Driver init and failure order deterministic. First display and button markers generated with camera and network absent.
- **Verify** Run a host driver spy and compile target. Confirm actual panel and control timing in FW-016.
- **Source** `B/ai_chatbot_t25s.cc`, `B/config.h`, `B/README.md`

### FW-007 · Implement native diagnostics

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-002, PR-001 · **Lane** Trace

**Own** `components/diagnostics/`

Port the timing contract into fixed event storage and post-run reporting. Add developer-only runtime, heap and stack commands and small release counters.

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

### FW-045 · Build the app-only flash and layout preflight tools

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-001, FW-004 · **Lane** Flash tools

**Own** `tools/flash/`, `docs/bench/layout.md`

Compare the installed geometry and rollback capability with the intended app-only layout. Implement a read-only slot/offset inspector, build-manifest verifier and explicitly invoked app-only writer with target/power/write-range checks. Document owner recovery for layout or bootloader incompatibility.

- **Accept** A dry run shows exact allowed ranges without private metadata. Active slot, incompatible bootloader/layout, missing rescue, wrong image and erase/whole-chip requests fail closed. No writer runs by default or from CI. Preserve installed NVS, OTA metadata outside the sanctioned selection operation, models and assets.
- **Verify** Fake flash backend covers both running slot cases, truncated writes and out-of-app intervals. Verify actual offsets and app-only install in FW-016 with approval.
- **Source** `B/partitions.csv`, `T/fw/otadata.py`, `T/fw/build_host.sh`

### FW-046 · Import legacy NVS through versioned readers

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-008, FW-001, SV-061, FW-004 · **Lane** Device migration

**Own** `components/migrate/nvs/`, `docs/bench/settings_compat.md`

Create an allowlisted, on-device, read-only settings reader for Wi-Fi profile ownership and settings versions. Keep both identity handles separate. Write validated app settings to a separately named namespace with last-write commit marker. Leave Wi-Fi SDK state and legacy namespaces untouched during the pilot.

- **Accept** Synthetic fixtures prove repeated boot does not duplicate or overwrite migration, unsupported/full/corrupt NVS falls back safely, and old reader remains usable after power loss at each write boundary. No NVS erase on init failure and no dumps. Token policy follows SV-061. The reader never copies tokens into fixtures or reports.
- **Verify** Compare pinned namespace/key layout privately, then use generated test stores with type, missing field, CRC and capacity cases. Verify Wi-Fi and identity behavior on device in FW-047.
- **Source** `F/main/settings.cc`, `F/main/main.cc`, `F/main/ota.cc`, `B/mic_level.cc`

### FW-010 · Prepare the first trial and rescue package

**S · 15 min** · **SIM-only** · **Bench** 0 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-009, FW-005, FW-006, FW-045 · **Lane** Build

**Own** `tools/recovery/`

Assemble the first pilot and owner-held archived legacy binary manifest, and wrap the FW-045 preflight for an offline recovery drill.

- **Accept** Reject active-slot target, incompatible bootloader, oversized image, missing rescue route or asset write. Produce a dry-run report.
- **Verify** Run valid and deliberately conflicting synthetic inventories and review with the board operator.
- **Source** `T/fw/otadata.py`, `B/partitions.csv`, `D/HANDOFF.md`

### FW-011 · Service duplex DMA on core 1

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-005, FW-006, FW-007 · **Lane** Audio

**Own** `components/audio/driver/`

Adapt ES8388 setup and implement bounded RX/TX notifications, physical slot extraction, sample timestamps, TX occupancy and actual transfer checks.

- **Accept** Each 240-frame descriptor maps to 10 ms. Failed or short I/O increments distinct counters and never counts as success. Zero steady callback allocation in driver tests. FW-016 and FW-041 check physical loss.
- **Verify** Run fake I2S short reads, timestamp continuity and TX drain vectors. Capture real overruns at FW-016.
- **Source** `F/main/audio/codecs/es8388_audio_codec.cc`, `B/ai_chatbot_t25s.cc`

### FW-013 · Port both Hungarian detectors

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** PR-023, FW-004, FW-012, FW-003, FW-063 · **Lane** DSP

**Own** `components/wake/`, `assets/wake/manifests/`

Bind the approved int8 models to the HAL and add cleared portable inference to the host golden tests where licensed, share features and reset thresholds and history correctly. Use declared approved asset inputs. FW-048 owns deterministic release packaging.

- **Accept** Both phrases produce distinct events. No detection from stale playback features. Record actual arena, cadence and held-out false accept/reject counts. FW-044 measures the legacy kernels and FW-057 verifies native dispatch and core load.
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

**Own** `components/net/link/`, `components/net/tls/`

Implement event-driven Wi-Fi reconnect, certificate/hostname/time checks, shared HTTPS transport and trust-root/credential interfaces. Expose lower-level connection timings and connection-resumption status to WSS.

- **Accept** Reject untrusted clocks, expired certs, host mismatch, plaintext and redirects in synthetic tests. One reconnect task and bounded jitter/backoff. Record full, accepted-resumption and offered/unknown cases separately.
- **Verify** Run fake link loss, time-sync delay, failure during TLS and stale scheduler callbacks. Confirm real Wi-Fi during FW-047.
- **Source** `F/main/protocols/tls_session_cache.cc`, `B/net_probe.cc`

### FW-067 · Bind the T25S HAL to the shared core

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-005, FW-007, FW-011, FW-013, FW-055, FW-062 · **Lane** Target HAL

**Own** `main/t25s/`, `components/board_ports/`

Adapt FreeRTOS events, timers, storage, DMA, panel, controls, power, connectivity and S3 wake callbacks to the same ports. Use unavailable responses for BLE and camera until FW-033 and FW-030 register their adapters.

- **Accept** The T25S links the same session, wire, DSP, eyes and playout sources as the sim robot. No duplicated turn logic. ISR boundaries transfer owned block IDs and preserve timestamps.
- **Verify** Compare event and error traces with the host contract tests and inspect includes and allocations. FW-016 and FW-023 qualify the physical path.
- **Source** FW-058 contract and FW-004 target composition.

### FW-015 · Compose an offline pilot

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-010, FW-011, FW-013, FW-014, FW-048, FW-067 · **Lane** Build

**Own** `main/startup/`

Start reserved memory, feedback, controls, capture and wake before radio. Wire health, diagnostics, self-test and a safe local return path.

- **Accept** Pilot package ≤3.5 MiB. No writes to shared assets. Local milestones and failed-health fallback visible in simulated boots.
- **Verify** Check map, image manifest and boot graph. Simulate camera, network and wake initialization failures.
- **Source** `F/main/main.cc`, `F/main/application.cc`

### FW-065 · Check whether IDF emulation catches an extra fault

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-009, FW-045 · **Lane** Emulation

**Own** `tests/emulation/`

Time-box the evaluation. Try Espressif S3 QEMU with a minimal build, synthetic partition image and pending-boot fault. Consider the IDF linux target only for an SDK-dependent queue or persistence wrapper with supported mocks.

- **Accept** Record pinned versions, extra failure found or reproducible coverage gained and cost. Keep only a repeatable check with unique value. A documented skip leaves mandatory host tests and T25S drills intact.
- **Verify** Compare the broken and good cases with FW-009 and FW-045. Reject unsupported board emulation, timings or use of device flash contents.
- **Source** [Emulation limits](ARCHITECTURE.md#emulation-limits).

### FW-066 · Add the IDF build matrix to CI

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-004, FW-015, FW-049, FW-067, FW-068 · **Lane** Target CI

**Own** `.github/workflows/t25s.yml`, `tools/target_quality/`

Build independent diagnostic and release profiles using the shared core, enforce the [map and package gates](QUALITY.md#required-ci-on-every-commit), freeze profile-specific static internal SRAM, DRAM and IRAM ceilings, and check partition fit, stack policy and notices. Keep host checks active.

- **Accept** Both profiles build cleanly. The same portable source manifest is compiled on host and target. CI rejects an oversized image, an over-budget map region, a missing asset notice or a divergent core source list. No device access.
- **Verify** Seed each failure and run clean builds twice. Re-run the v1 fixtures with the host build and retain numeric summaries.
- **Source** FW-004, FW-049 and the device build scorecard.

## W3 · Boot, speech and latency on the robot

### FW-056 · Add a local heard-you cue without delaying the answer

**M · 20 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-020, FW-021, FW-014, PR-005 · **Lane** Local feedback

**Own** `components/cues/heard_you/`

Show a brief thinking acknowledgement on authoritative endpoint, locally rendered before any model result. Default to visual. A short audible variant requires separate acoustic and owner acceptance. Compose with FW-023.

- **Accept** Endpoint control receipt to visible cue ≤100 ms median in ≥20 warm short non-tool trials. Zero additional clipped/dirty capture or delayed first answer due to the cue. Cue never counts as audible answer.
- **Verify** Test stale endpoint events, empty turn, cancel, busy display and immediate first PCM. Audition independently in PR-019.
- **Source** New behavior based on D/OWN_STACK_ASSESSMENT.md latency budget

### FW-016 · Prove local boot and first rollback

**M · 35 min** · **BENCH-required** · **Bench** 75 min · **Owner** 15 min · **Calendar** 0 min

**Needs** FW-015, FW-066, PR-003, PR-024 · **Exclusive** bench

**Own** `tests/board/local/`

Under owner control prove the pending-boot flow, local pilot and return to the fork. Measure offline reset, feedback, detection and microphone service.

- **Accept** Ten resets in each known-network and service-unreachable controlled cohort meet ≤1 s visual and ≤2.5 s local wake in all ten. Verify both phrases across trials and ≥25% faster matched local-ready median than M0. Failed health or pre-confirm reset returns to the known-good fork. Zero lost normal RX blocks.
- **Verify** Use MIGRATION slot procedure, both wake phrases and a disconnected server. Re-run a legacy turn after undo.
- **Source** `B/partitions.csv`, `D/FW_PERF_REVIEW.md`

### FW-057 · Verify S3 wake optimization on the native pilot

**M · 30 min** · **BENCH-required** · **Bench** 90 min · **Owner** 10 min · **Calendar** ≥60 min within bench

**Needs** FW-016, FW-044, FW-048 · **Exclusive** bench

**Own** `tests/board/wake_native/`

Repeat the dispatch and CPU checks on the actual independent build and compare the two model profiles with the legacy baseline where available.

- **Accept** Confirm the actual optimized path for each supported hot op or document the reference fallback and rationale. Report native load and cadence by model with measured idle and ISR load. Both models meet the scorecard quality gate and CPU probes avoid missed audio deadlines.
- **Verify** Check runtime or map-plus-dispatch evidence and equivalent model outputs against FW-044's C/reference results. Keep missing historical diagnostics explicit. Include ≥1 h of negative playback.
- **Source** FW-044 evidence and `D/OWN_STACK_ASSESSMENT.md` (“CPU evidence and gaps”)

### FW-047 · Prove Wi-Fi and device identity across the first switch

**M · 30 min** · **Both** · **Bench** 45 min · **Owner** 20 min · **Calendar** 0 min

**Needs** FW-046, FW-017, FW-018, FW-016, FW-057, FW-055, SV-063, SV-061, PR-024 · **Exclusive** bench

**Own** `tests/board/provisioning_transition/`

Use a provisioning/hello smoke profile on the real device to run approved saved-network continuity and native credential provisioning. Exercise missing settings, revoked native identity and owner-held re-enrollment. Verify old auth and network on local rollback.

- **Accept** Native and fork each reconnect with the expected credential scope. Wrong or revoked native credential denies admission. Supported recovery restores it. A reset during settings promotion leaves usable old settings. Any fallback QR/network recovery is owner-observed and checked again with FW-031.
- **Verify** Run synthetic transition first, then one real promotion, one interrupted promotion, one fork rollback and one recovery under approved provisioning. Record outcome flags and timing only.
- **Source** `F/main/ota.cc`, `F/main/settings.cc`, `D/HANDOFF.md`

### FW-023 · Integrate native speech on the T25S

**M · 40 min** · **Both** · **Bench** 60 min · **Owner** 15 min · **Calendar** 0 min

**Needs** FW-016, FW-017, FW-020, FW-021, FW-022, FW-047, FW-056, SV-063, PR-017, FW-067 · **Exclusive** bench

**Own** `main/voice/`

Replay the integrated host turn with the selected cue and join transport, state, cues and media in a pilot build. Test powered wake, cold reconnect, manual stop and blocked writer against the isolated Pi candidate from PR-024.

- **Accept** Ten consecutive warm turns complete, zero RX loss, no stale playback and one clean cold recovery. Fallback image stays usable. Emit the markers for the wake/visual/resume and local cue gates.
- **Verify** With owner run board traces, one interrupted call and a return drill. Export numeric evidence for PR-008.
- **Source** New integration, `D/OWN_STACK_ASSESSMENT.md` lines 615–703

### FW-051 · Select TLS hardware acceleration using paired measurements

**M · 45 min** · **Both** · **Bench** 75 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-023, FW-055 · **Exclusive** bench

**Own** `profiles/tls_trials/`, `tests/board/tls/`

Verify both profiles against synthetic trust and reconnect cases. Compare the legacy software AES/external-buffer configuration to SDK hardware AES, SHA and RSA when the negotiated stack uses them. Keep peer, certificate chain, cipher policy, clock, buffer settings and network cohort fixed. Use stock SDK implementations with no custom crypto.

- **Accept** Enable only configurations with ≥10% lower median TLS CPU per full handshake or ≥10% lower TLS handshake p95, other metric no worse than 105% of software, zero validation/correctness regressions and full scorecard memory floors in eligible idle/voice/BLE states. Otherwise keep software AES and record the measured reason. Hardware-path evidence required for any accelerator claimed.
- **Verify** Alternate ≥30 full and ≥30 confirmed-resumed handshakes per variant when supported. Measure DNS/TCP/TLS/upgrade separately, TLS task CPU, handshake energy where available, internal minimum and largest DMA. Repeat chosen profile in FW-052 with active BLE. Classify ticket offers separately.
- **Source** `B/config.json`, `F/sdkconfig`, `D/OWN_STACK_ASSESSMENT.md` (“TLS, Wi-Fi and BLE”)

## W4 · Household parity

### FW-024 · Restore controls and power policy

**M · 30 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-020, FW-017 · **Lane** Board

**Own** `components/power/`

Port battery and charge reporting, physical volume, inactivity dim, button wake and warm-window policy. Preserve voice wake offline.

- **Accept** Brightness and renderer sleep together after five idle minutes. Button and both models resume. Low power blocks updates. No reconnect loop.
- **Verify** Use fake time, simulated charging states and real wake checks in PR-009. Log reconnect cohorts.
- **Source** `B/battery_monitor.cc`, `B/ai_chatbot_t25s.cc`

### FW-026 · Restore earcons and offline errors

**M · 25 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-022, FW-021 · **Lane** Display

**Own** `components/cues/explicit/`

Adapt start, end and completion cues, local connectivity errors and quiet policy. Keep automatic resume visual by default.

- **Accept** No cue overlaps speech or leaks into clean history. Distinct error outcomes work offline. Cancel does not drop the next allowed cue.
- **Verify** Review the synthetic event timeline. PR-009 owns the listening test across five wake/resume pairs.
- **Source** `B/earcons.cc`, `D/display-eyes/STATUS_UX_SPEC.md`

### FW-027 · Dispatch typed device operations

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-020, PR-016, SV-023 · **Lane** Control

**Own** `components/tools/registry/`

Register capabilities, deadlines and one-shot results for status, volume, Wi-Fi setup and extension points. Run optional work through resource leases.

- **Accept** Duplicate call executes once. Unknown, stale, unauthorized and late calls fail safely. A stuck job cannot block a turn.
- **Verify** Drive synthetic IDs and deadlines with a fake worker. Inspect handlers on session close.
- **Source** `F/main/mcp_server.cc`, `B/bag_manager.cc`

### FW-028 · Apply live audio tuning safely

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-027, FW-019, FW-008, SV-033 · **Lane** Control

**Own** `components/tools/tuning/`

Expose bounded readback, revision and persistence for gain, sensitivity, VAD, NS, wake and encoder options supported by the build.

- **Accept** Invalid or stale requests change nothing. Frame-safe changes apply at boundary. Reopen or reboot settings report pending and preserve safe defaults.
- **Verify** Test extremes, conflicting updates, reboot and rollback. Compare admin readback in PR-009.
- **Source** `B/mic_level.cc`, `F/main/audio/audio_tuning.h`

### FW-029 · Qualify the speech memory profile

**M · 35 min** · **BENCH-required** · **Bench** 75 min · **Owner** 10 min · **Calendar** 0 min

**Needs** PR-008, FW-024, FW-025, FW-026, FW-028, FW-057 · **Exclusive** bench

**Own** `tests/board/memory/`

Compare full-size internal and PSRAM Opus stacks, frontend variants and capped eyes. Select the least costly passing profile.

- **Accept** Connected idle ≥95 KiB free internal and ≥32 KiB largest internal DMA. Voice ≥40 KiB free internal and ≥32 KiB largest DMA. Core 1 idle ≥25% in steady voice with eyes enabled. Zero cache faults or missed deadlines. FW-052 proves the BLE cohort.
- **Verify** Run matched idle, speech, cancel, decoder reopen and flash-quiescence tests. Record task placement, stack lows and CPU deltas.
- **Source** `F/main/audio/audio_service.cc`, `D/FW_PERF_REVIEW.md`

## W5 · Peripherals and demo

### FW-030 · Lease the GC0308 camera

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-006, FW-027, FW-067 · **Lane** Camera

**Own** `components/camera/driver/`

Implement the camera HAL and lazy QVGA capture, grayscale access and bounded JPEG handoff. Arbitrate preview, provisioning and vision.

- **Accept** One lease only. Refuse fragmented DMA, clean up failed starts and return all frames after interruption.
- **Verify** Inject cancel at each callback and low largest-block cases. Confirm one real frame and recovery during FW-037.
- **Source** `F/main/boards/common/esp_video.cc`, `B/ai_chatbot_t25s.cc`

### FW-031 · Provision with offline Wi-Fi QR

**L · 55 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-030, FW-024, FW-025, FW-046, PR-016 · **Lane** Camera

**Own** `components/provision/`

Port QR parsing, camera decode, local prompts, first setup, saved-network outage and user-requested modes. Test-join before adding a network.

- **Accept** A valid QR restores operation. Two synthetic invalid profiles, timeout and cancel preserve the saved prior connection and leave no private data in output. Provisioning returns its camera lease on every exit.
- **Verify** Run generated nonprivate parser cases, bad join and manual exit. FW-037 owns the supervised real scan without capturing private data.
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
- **Verify** Replay protocol frames and forced disconnect. Measure with the existing bag in FW-037.
- **Source** `B/bag_manager.cc`

### FW-034 · Restore named bag controls

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-033 · **Lane** Bag

**Own** `components/bag/commands/`

Implement selection, naming, list, status, brightness and playback. FW-054 owns playlist, contents and removal.

- **Accept** Ambiguous selection asks for clarification. Wrong claim denied and duplicate physical command suppressed. Settings readback matches requested named device.
- **Verify** Use two synthetic bags, mixed geometry and a denied claim. Check a reversible operation on the actual bag in FW-037.
- **Source** `B/bag_manager.cc`, `B/bag_magic.cc`

### FW-054 · Preserve bag playlists and destructive-operation readback

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-034, SV-037 · **Lane** Bag playlists

**Own** `components/bag/playlist/`

Split playlist reconciliation, reserved slot rules, contents and animation removal from basic bag controls. Use the same lease and operation IDs.

- **Accept** Zero reserved-slot writes. An ambiguous removal or lost acknowledgement is reconciled by actual readback before another mutation. Wrong device claim denied.
- **Verify** Replay two bag fixtures with reordered results and mismatched resource IDs. Verify on the physical bag in FW-037.
- **Source** `B/bag_manager.cc`, `B/bag_magic.cc`

### FW-035 · Resume one cloud bag job

**M · 45 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-033, FW-032, SV-059, PR-016 · **Lane** Radio

**Own** `components/bag/jobs/`

Download approved assets, persist checkpoints, defer upload until idle and reconcile resource ID, lease and playlist. Report completion once.

- **Accept** Second generation refused while busy. Mid-transfer abort or restart never falsely reports success, overwrites reserved slots or duplicates notification.
- **Verify** Use SV-038 job fixtures with interrupted fetch, stale lease and reconnect. Verify the simulated readback before done. FW-037 checks the real bag.
- **Source** `B/bag_magic.cc`, `D/BAG_CLOUD_PLAN.md`

### FW-036 · Restore local transit scheduling

**M · 35 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-027, FW-025, FW-008, SV-035, PR-016 · **Lane** Control

**Own** `components/schedule/`

Port four local entries, Budapest clock rules, idle-only triggers, remote editing and expiring eyes line. Preserve one-shot semantics.

- **Accept** Duplicate minute, DST repeat, busy window and missing time never cause duplicate announcements. Stale line dims and clears by expiry.
- **Verify** Replay fake clocks across midnight and DST, edit an active slot and test a scheduled run in FW-037.
- **Source** `B/schedule.cc`, `D/MENETREND_PROACTIVE_FIRMWARE.md`

### FW-037 · Exercise optional jobs on the robot

**M · 45 min** · **Both** · **Bench** 90 min · **Owner** 35 min · **Calendar** 0 min

**Needs** PR-009, FW-031, FW-034, FW-035, FW-036, FW-054, SV-039, SV-040 · **Exclusive** bench

**Own** `main/features/`

Integrate optional job owners and repeat the lease-fault matrix with HAL doubles first. Exercise camera, provisioning, bag and transit with owner-controlled trial services.

- **Accept** Complete a success and timeout/denial case each for camera, provisioning, bag and transit. Ten wake attempts during optional work cause no reset or silent loss. All leases return and actual bag readback agrees. FW-052 runs the sustained mixed-memory matrix.
- **Verify** Run contention matrix, confirm old network recovery, actual BLE readback and matching spoken/display route. Restore trial settings.
- **Source** `D/OSSZEFOGLALO.md`, `D/MENETREND_PROACTIVE_FIRMWARE.md`

### FW-052 · Qualify memory through conversation and bag BLE handoff

**M · 35 min** · **BENCH-required** · **Bench** 90 min · **Owner** 15 min · **Calendar** 0 min

**Needs** FW-037, FW-051, FW-054 · **Exclusive** bench

**Own** `tests/board/ble_voice/`

Start real bag BLE transfer, wake during activity, checkpoint/yield bulk work while the voice turn runs and resume the same resource. Tune resource policy through FW-006 handoff if required.

- **Accept** Across ≥20 real handoffs, meet ≥95 KiB connected-idle internal, ≥40 KiB mixed internal low-water and ≥32 KiB largest internal DMA at idle and across the mixed run. Zero lost capture blocks, unexplained underruns or leaked leases. Report BLE activity and refusals.
- **Verify** Measure from pre-lease through reconnect/cleanup with release counters. Verify rejected unsafe simultaneous jobs and repeat chosen TLS profile under load. A run without active BLE at wake does not count.
- **Source** `D/OSSZEFOGLALO.md`, `B/bag_manager.cc`

## W6 · Release qualification and rescue

### FW-038 · Stage authenticated inactive-slot updates

**L · 60 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-009, FW-017, FW-024, SV-043, PR-016 · **Lane** Recovery

**Own** `components/update/download/`

Fetch pinned release metadata and artifact in maintenance. Check size, target, integrity, local power and availability of an older reader before selection.

- **Accept** Active image and selection unchanged after wrong board, oversized, truncated, corrupt or incompatible manifest download. No update starts under speech. Full restart of an interrupted download works without reusing partial bytes.
- **Verify** Run fake flash and streaming faults against SV-043 manifest fixtures. Review cache-off call graph.
- **Source** `F/main/ota.cc`, `B/partitions.csv`

### FW-039 · Keep resources readable across A/B

**M · 40 min** · **SIM-only** · **Bench** 0 min · **Owner** 0 min · **Calendar** 0 min

**Needs** FW-008, FW-048, FW-025, FW-031, FW-045 · **Lane** Build

**Own** `components/update/assets/`, `assets/packs/`

Bind each app to a compatible asset pack, with redundant metadata, embedded fallback and old-reader checks. Build optional resources with notices and keep legacy resources unchanged until the transition is proven.

- **Accept** Two ≤3 MiB banks only when proven safe. Interrupted publish preserves prior mapping. No shared rewrite if old reader or capacity check fails.
- **Verify** Run interrupted staging, corrupted manifest, previous app and immutable fallback combinations. Inspect measured pack sizes.
- **Source** `F/main/assets.cc`, `B/partitions.csv`

### FW-040 · Demonstrate two independent builds

**M · 30 min** · **BENCH-required** · **Bench** 45 min · **Owner** 10 min · **Calendar** 0 min

**Needs** PR-010, FW-038, FW-039, SV-043, PR-025 · **Exclusive** bench

**Own** `tests/board/recovery/`

Use the sanctioned app-only path to replace the remaining legacy slot for a temporary qualification window after PR-025 and FW-038/FW-039 pass. Run nominal alternating boots. FW-053 owns interrupted OTA and explicit rollback faults.

- **Accept** Two independent compatible Mikrobi builds alternate successfully, each starts offline, accepts both wake phrases across runs and completes a native turn. Owner-held legacy rescue preserved.
- **Verify** Keep household production on A. Observe selected slot before and after each trial. Verify local wake, conversation and preserved settings after undo.
- **Source** `B/partitions.csv`, `D/OWN_STACK_ASSESSMENT.md` lines 846–877

### FW-053 · Exercise interrupted OTA, pack publish and post-confirm undo

**M · 40 min** · **Both** · **Bench** 90 min · **Owner** 20 min · **Calendar** 0 min

**Needs** FW-040, FW-039, FW-046, FW-048 · **Exclusive** bench

**Own** `tests/board/update_faults/`

Split fault injection from the nominal two-slot install. Test interruption during app fetch and pack publish, failed pending boot and explicit undo after a confirmed regression.

- **Accept** Each fault leaves at least one bootable compatible app and resource set, no provisioning loss or NVS erase and a normal voice turn after restoration. Verify staged pack/manifest versions and settings readback after changing a supported setting, then reversing it via the prior reader's supported controls.
- **Verify** Inject synthetic faults at every write boundary and owner-approved selected reset points on the board. Include approved physical power-loss points during OTA. Exercise the old reader and immutable fallback. Verify both native builds before the window closes. Follow the A return rule between windows and recreate the pair from those digests for PR-012.
- **Source** `B/partitions.csv`, `F/main/assets.cc`, `F/main/ota.cc`

### FW-041 · Stress memory and interruption

**M · 30 min** · **BENCH-required** · **Bench** 90 min · **Owner** 10 min · **Calendar** 0 min

**Needs** FW-053, FW-029, FW-052 · **Exclusive** bench

**Own** `tests/board/churn/`

Run at least 100 mixed cycles over at least 60 minutes with reconnect, cancelled playback, QR and concurrent demand for conversation, BLE, camera and OTA. Verify each permitted overlap and required denial or queue deferral. Inject a network drop and a server stall.

- **Accept** Over 100 mixed cycles zero crashes, lost nominal blocks, leaked leases or unexplained underruns. Idle ≥95 KiB, mixed low-water ≥40 KiB and largest internal DMA ≥32 KiB under the required voice/BLE cohort. Warmed free-memory drift ≤5% without downward trend.
- **Verify** Record FreeRTOS task-switch and run-time trace, heap and stack watermarks, and worst core utilization. Apply the [stress gates](QUALITY.md#embedded-stress-and-release-evidence) and repeat the worst case with release counters.
- **Source** `D/FW_PERF_REVIEW.md`, `B/dev_console.cc`

### FW-042 · Select battery policy and release build

**M · 40 min** · **Both** · **Bench** 75 min · **Owner** 20 min · **Calendar** 0 min

**Needs** FW-041 · **Exclusive** bench

**Own** `profiles/release/`, `tests/board/power/`

Check policy transitions on the host clock first. Compare short warm windows, dim idle and cold connect. Freeze the smallest fully featured passing build and its reversible settings.

- **Accept** Document energy and cold p95 for 30/60/120 s windows. Select an owner-approved profile preserving both wake words, ≤3.5 MiB package, memory/audio/boot floors and no developer REPL.
- **Verify** Repeat controlled power and boot tests. Check map, approved dependencies and packaged manifest. Flag unavailable current measurements.
- **Source** `B/battery_monitor.cc`, `D/OWN_STACK_ASSESSMENT.md` lines 816–846

## W7 · Cutover, daily use and acceptance

### FW-043 · Audit daily-use device evidence

**M · 25 min** · **BENCH-required** · **Bench** 90 min · **Owner** 15 min · **Calendar** 0 min

**Needs** PR-026, FW-042 · **Exclusive** bench

**Own** `tests/evidence/release/`

After PR-026 collect numeric counters and repeat release boot, latency, memory, CPU and offline recovery checks with the owner.

- **Accept** Every firmware scorecard row and applicable shared release gate passes on the observed pair. No unexplained reset, rollback or skipped task. Both slots and resource versions documented.
- **Verify** Compare matched runs with PR-002 and reconcile owner-observed failures with boot and turn counts.
- **Source** New release gate based on `D/FW_PERF_REVIEW.md`
