# Working on Mikrobi firmware

## Scope and permissions

- Write all engineering work in English, including documentation, comments, identifiers, tests, diagnostics and commits. Hungarian speech, localized UI and language fixtures are product data. Use approved synthetic examples.
- Take one task from [the work breakdown](docs/TASKS.md). Check its prerequisites, reserve its paths and record the interface revision. Keep edits in this repository. Leave the legacy trees, other sessions' changes and the sibling repository alone. Coordinate cross-repository changes through the shared PR owner before changing a contract.
- Never print, copy, commit or paste secrets, private configuration, household values, NVS or Wi-Fi data, auth material, raw logs, recordings, transcripts, photos or biometric data. Use synthetic fixtures, owner-managed runtime injection and an allowlist of numeric measurements. Redact before output. Disable payload and header dumps. Ignore rules are a backstop.
- No flashing, OTA, boot selection, erasure, deployment, route switch, service restart, production migration or live side effect without explicit owner approval for that operation. Agree on the target, previous version, recovery procedure and exclusive operator first. A plan or previous experiment grants no rollout authority. Never launch a browser for this work. Never ingest private robot-mic clips into the repo or shared CI. Any cleared in-place comparison is owner-run and exports approved aggregate numbers only.
- Commit only when asked. Use Conventional Commits with a scope, task ID and imperative subject, for example `test(media): FW-018 add short-frame vectors`. Keep changes and notices reviewable per task. Never push unless requested.

## Implementation gates

Apply the [quality gates and task definition of done](docs/QUALITY.md) when implementing or reviewing a task.

The host gate smoke target is available. Implement feature tasks when requested. Use the [wave schedule](docs/SCHEDULE.md) and task mode. Budget AI effort separately from bench, owner and calendar time. Start with the host conversation. Only the owner may operate an approved live window. Keep production on the original pair through pre-cutover qualification. The gates below apply when their targets exist. Use the [firmware scorecard](docs/SCORECARD.md) for release acceptance.

1. Build the portable core and sim robot on macOS and Linux first. Run deterministic headless WAV, frame parity, v1 conformance, cancellation and N-client isolation tests. No real device, paid service or mic in CI. After PR-023, reproduce the ESP-IDF v6.0.2 ESP32-S3 environment. Read the legacy host wrapper for setup only. It targets the fork. Use separate repository-local build directories for diagnostic and release profiles. Avoid simultaneous builds against one configuration. Never run a combined build/flash target.
2. Run changed-component host tests, shared [wire vectors](../mikrobi-server/docs/PROTOCOL.md) for protocol changes and, once the target exists, a clean `idf.py build` for both profiles. Verify identical portable source lists across targets. Check `idf.py size-components`, map, partition fit, stack policy, notices and packaged size. Keep generated output local and ignored. Treat new warnings, unsafe cache-off paths or unbounded audio allocations as failures.
3. With the owner, reserve the single board and console. Use the filtered equivalent of `tools/robot_cmd.py`, never an unfiltered serial dump. Recheck recovery before any boot test. For media, memory, radio, startup or update changes, run the affected real-board scenarios and failure path in [MIGRATION](../mikrobi-server/docs/MIGRATION.md#measurement-contract). Simulation and emulation cannot close those gates. Rehearse the archived legacy binary and matching add-on return before installing two Mikrobi slots for daily use.
4. Collect `LATENCY` markers, audio gaps, queue age, `mem`, `mem full`, diagnostic runtime deltas and reset-to-ready events outside the hot path. Verify stack placement, internal and DMA largest blocks, and acoustic output separately from PCM submission. Keep one valid app and its readable assets through every update.

## Run the local gates

- Run `tools/ci.sh` from the repository root before handoff. Run `tools/ci.sh --fast` for size, source boundaries, formatting and dependency notices. On a new clone, install the host tools listed in the [README](README.md#run-the-quality-gates).
- To enable the optional pre-commit hook, run `git config --local core.hooksPath .githooks`. It rejects partially staged paths before checking the working tree. Run the full gate before review and use per-preset directories for builds.
- Use [gate proof and limits](docs/quality/GATE_PROOF.md) when adding portable components, approved dependencies or map profiles.

## Assembly and SIMD

Use portable C/C++ and supported optimized libraries by default. Prefer esp-nn S3 kernels for TFLM/microWakeWord, esp-dsp PIE routines for FIR and resampling, ESP-SR where qualified and SDK hardware AES/SHA/RSA when the TLS profile passes FW-051. Keep hand-written assembly out by default. Consider PIE intrinsics or a small assembly routine only with FreeRTOS run-time stats and cycle counts showing ≥5% of a core in the loop, with ≥10% the normal threshold for assembly. Keep a C reference, bit-exact or explicitly bounded-tolerance tests and before/after audio and resource results. FW-044 and FW-057 verify actual wake kernel dispatch and load. Evaluate eyes inner loops only after dirty rectangles and internal-RAM line buffers, and PCM conversion only after measuring the portable implementation.

Report the revision, scenario, denominator, failures, p50, nearest-rank p95, p99, maximum and delta from the frozen baseline. Keep cold, warm, tool, greeting and automatic-resume results separate. Label estimates and unavailable observations. Include commands actually run, outstanding gates, affected licenses and the undo procedure in handoff. A skipped gate stays open.
