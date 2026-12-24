# Mikrobi firmware

A new client for the current ai-chatbot-t25s prototype. Phase 1 replaces the xiaozhi fork in daily household use with our firmware and [our server](../mikrobi-server/README.md). Success requires Hungarian voice and feature parity, measured reductions in latency and local boot time, more free internal RAM and proven two-slot recovery. Every part must pass its [10/10 scorecard gate](docs/SCORECARD.md).

## What works today

It is an alpha for one robot. Each task states in its [evidence](docs/evidence) what was tested.

- **Tested on the host**: the portable core and the sim robot against the Python service, and the whole robot on doubles of its drivers. That covers button, wake phrases, audio, eyes, volume, battery, cues, Wi-Fi link, start order and recovery.
- **Built in hosted CI**: the ESP-IDF application for the T25S, without wake models. A build from this repository listens to its button only.
- **On the robot**: one first trial with `1.0.0-alpha.1`, which answered two of four questions ([FW-067](docs/evidence/FW-067.md)). Wake phrases, volume, battery, cues and the recovery came later and have not been tried there. Latency, memory and load are not measured.
- **Not built**: updates over the network, camera, Bluetooth and the bag, voice interruption. Settings are not kept over a restart, because writing them waits for the owner's decision.

## Technology

Use one portable C++ core with a thin HAL and two targets. Start with the [macOS/Linux sim robot](docs/ARCHITECTURE.md#sim-robot) using host sound or WAV, desktop eyes, keyboard, normal sockets and file storage. Run N headless clients against the Python service. After a successful Hungarian conversation, bind the same core to ESP-IDF v6.0.2 with direct C drivers, FreeRTOS ownership by core, fixed audio pools and a single authenticated WSS connection. Keep the ES8388 at 24 kHz duplex and the conversation half-duplex. Carry forward both microWakeWord models and the eyes engine after provenance checks. Cross-build and run [S3 QEMU](docs/ARCHITECTURE.md#emulation-limits) on the Mac from W2. Use the [flash gate](../mikrobi-server/docs/MIGRATION.md#flash-gate) for one early load probe. Finish features on the sim before qualifying 20 ms Opus, visual resume and local-first boot on the T25S. The existing microphone and speaker stay in place. Voice interruption is deferred.

## Start here

- [Quality](docs/QUALITY.md) defines contract, CI, review and release regression gates.
- [Architecture](docs/ARCHITECTURE.md) defines shared code, CI, emulation limits, deadlines, memory, A/B and reuse.
- [Tasks](docs/TASKS.md) and [schedule](docs/SCHEDULE.md) define AI effort, owner time and board windows. The [joint schedule](../mikrobi-server/docs/SCHEDULE.md#start-together) assigns the first four sessions.
- The server repository owns the [wire contract](../mikrobi-server/docs/PROTOCOL.md), [shared PR tasks](../mikrobi-server/docs/TASKS.md), [measurement rules and rollback](../mikrobi-server/docs/MIGRATION.md).
- Read [agent rules](AGENTS.md) before work. Keep both repositories as siblings for these links.

## Run the quality gates

Use CPython 3.12.12, uv 0.9.13, cppcheck 2.23.0 and a reviewed Clang toolchain with the host sanitizer runtimes. The gate installs CMake, Ninja and the LLVM lint tools from the lock. The hosted uv wheel bootstrap is also available locally.

```sh
python3.12 -m pip install --only-binary=:all: --require-hashes -r docs/quality/uv-bootstrap.txt
tools/ci.sh
```

The script runs the debug ASan/UBSan, optimized release and TSan presets in separate build directories. Run `tools/ci.sh --fast` for pre-commit checks. [Host toolchain](docs/quality/host.toml) · [Gate proof](docs/quality/GATE_PROOF.md)

## Build the T25S image

`.github/workflows/t25s.yml` builds both profiles with ESP-IDF v6.0.2 on a hosted runner, on `main`, `gate/**`, `target/**` and pull requests. In an ESP-IDF v6.0.2 environment `tools/build/t25s.py release` does the same. It builds twice from nothing, compares and checks the images and writes `build/t25s-release/manifest.json`. It never talks to a device.

## Layout

| Path | Responsibility |
|---|---|
| `host/` | Sim robot builds, desktop and headless launchers, host drivers and N-client tests |
| `main/` | T25S composition, HAL bindings and startup |
| `components/` | Portable core, HAL contracts, board drivers, media, wake, session and UI |
| `profiles/` | Reproducible diagnostic and release build inputs, and the facts of each board |
| `assets/` | Empty. The wake models have no cleared rights, so only a private build has them |
| `tests/` | Host vectors, on-device scenarios and fault tests |
| `tools/` | Build, flash preflight, packaging and trace tooling |
| `docs/` | Decisions, work orders and device schedule |

The sim robot, T25S and web demo speak Mikrobi v1. Keep the legacy system in production through pre-cutover qualification, restoring the board between approved trials. Cutover installs two Mikrobi images and switches the matching server. Full rollback re-flashes the archived legacy binary and restarts the legacy add-on. Preserve a valid app and readable assets through every write.
