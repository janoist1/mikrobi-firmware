# Firmware code quality

Firmware earns 10/10 when every required code gate passes and the release build has evidence for every applicable [device scorecard](SCORECARD.md) row. Apply these rules as the build targets and harnesses land. An unavailable check stays open and blocks any promotion that requires it.

## Contracts before implementation

The server owns Mikrobi v1. PR-005 freezes the wire document and positive and negative vectors, PR-016 freezes service fixtures, and PR-028 publishes the machine-readable contract. Pin the schema, vector revision and digest on both builds. Validate generated or hand-written C++ bindings against the same schema as Python. Check the packed wire layout, bounds and control fields against the schema, then independently encode and decode shared vectors in both directions. Keep independently checked expected bytes and denial cases. [Protocol](../../mikrobi-server/docs/PROTOCOL.md) · [Shared tasks](../../mikrobi-server/docs/TASKS.md)

Freeze the HAL signatures, ownership, cancellation and timing rules, dependency direction and portable source manifest at each wave boundary. Start with FW-058. The host and both ESP-IDF profiles consume the same portable core. Platform headers, task primitives and drivers stay behind the HAL. Changes to frozen wire, HAL or module boundaries require an explicit contract-change task with affected owners, revised interfaces and failure vectors, revision and compatibility decisions, and an undo procedure. Land the approved contract and checks before consumer code. [Architecture](ARCHITECTURE.md#one-core-two-targets)

## Required CI on every commit

Run pinned tools on every proposed integration commit and on the integrated revision. FW-049 owns the macOS/Linux host jobs. FW-066 enables the ESP-IDF v6.0.2 ESP32-S3 jobs when the target lands in W2. Use synthetic fixtures, loopback and local doubles. Archive allowlisted results with tool, build and fixture revisions.

| Gate | Tools and pass criteria |
|---|---|
| Compile and style | Build authored C and C++ with `-Wall -Wextra -Werror` on host and target. Run `clang-format --dry-run --Werror` on authored C/C++ and headers. Zero compiler or format failures. |
| Static analysis | Run `clang-tidy` against the compile database with `--warnings-as-errors='*'` and `cppcheck --enable=warning,style,performance,portability --error-exitcode=1` on authored code with the pinned configuration. Zero findings outside reviewed, narrow suppressions linked to a task. Reject forbidden dependencies, divergent core source lists and authored production files over 600 physical lines. |
| Host tests and sanitizers | Build with CMake and run `ctest --output-on-failure` for unit and headless integration suites on macOS and Linux, including builds with `-fsanitize=address,undefined -fno-sanitize-recover=all`. Run a separate `-fsanitize=thread` build for concurrent core and socket tests on a supported runner, starting with Linux. Require zero failures and sanitizer reports. Record runner limitations and the affected suites. Keep concurrency checks running on a supported runner wherever feasible. |
| Golden audio and interoperability | Run FW-063 on both hosts and PR-017 against the Python build. Require every vector and scenario to pass, exact event ordering and sample counts, all signal measurements within frozen per-fixture tolerances, and zero stale PCM. Reject unsupported versions and robot/sim/demo crossover. |
| Sim stack high-water | FW-068 measures peak stack use on instrumented host workers during headless turns, cancellation, reconnect and lease contention. Exercise a fixed per-worker stack budget and require measured slack of at least the greater of 512 B and 20% of that budget. Report uninstrumented workers as gaps. Compare each actual FreeRTOS task separately on the board, including driver tasks. |
| ESP-IDF package and map | Run clean `idf.py build` and `idf.py size-components` for diagnostic and release profiles. Each packaged app must be ≤3.5 MiB and fit its slot. Parse the linker map and enforce separate byte ceilings for static internal SRAM overall, DRAM and IRAM. Count internal static sections including zero-initialized data and no-init reservations, use physical ranges to avoid double-counting aliases, and report flash and PSRAM separately. FW-066 pins reviewed numeric ceilings per profile from the first accepted build maps in W2. Each ceiling must be at most its frozen map usage and usable linker capacity. Fail on missing or unknown accounting, region overflow or a ceiling breach. Runtime heap and DMA floors still require board measurements. |

## Review and conventions

- Every task diff, including its acceptance tests, needs approval from a different model than the author. Record both model identifiers, the reviewed revision, findings and resolutions. A different session of the same model does not qualify. Review material revisions again.
- Land acceptance tests with the behavior they check. For each changed critical path in framing, session fencing, audio timing, resource leases or OTA recovery, use mutation testing or deliberately break the behavior in an isolated worktree. Record that the named test goes red for the intended reason and returns to green after restoring production behavior. A build failure does not demonstrate an acceptance assertion.
- Use one integration branch, `main`, and short-lived task branches. Keep each authorized commit small and scoped to one task. Reserve the task's paths and reference interfaces before edits. Follow [agent rules](../AGENTS.md) for commit and push authorization.
- Cap authored production files at 600 physical lines. Aim for functions under 40 physical lines and split around a distinct responsibility when that improves clarity. Explain longer functions in review. Remove dead code, unused dependencies and obsolete paths. Every TODO needs an active task ID.
- Use FW-003's reviewed dependency and license allow-list. Record the pinned version or digest, provenance, applicable SPDX license expression or exact terms, notice and distribution obligations for each direct and transitive dependency, tool, model and asset. CI fails on unlisted versions, licenses or missing notices. Review exceptions before use. [Architecture](ARCHITECTURE.md)

## Embedded stress and release evidence

Use FW-050 and FW-068 to exercise scripted failure scenarios in CI as capabilities land. Request conversation, BLE, camera and OTA concurrently. Assert every admitted overlap and every required pause, defer or denial follows the architecture's resource policy. Inject network drops, stalled server writes and power loss at OTA write, publication and boot-selection boundaries using synthetic flash. Check bounded recovery, return of buffers and leases, no stale output, and preservation of one bootable compatible app and readable assets.

On the owner-approved T25S bench, FW-041 runs at least 100 mixed cycles over at least 60 minutes, including the same concurrent demand. FW-053 covers selected physical OTA power-loss points and recovery. Use FreeRTOS task-switch and run-time trace on the diagnostic profile and repeat the worst case with release counters. Record per-task stack high-water, heap minimum and largest block by capability, core utilization, queue age and audio gaps. Require stack slack of at least the greater of 512 B and 20% of each provisioned task stack, zero unexplained resets or audio loss, zero leaked leases, the scorecard's ≥95 KiB connected-idle internal, ≥40 KiB mixed internal low-water and ≥32 KiB largest internal DMA, and FW-041's ≤5% warmed memory drift. The owner approves and operates each live fault window under the existing recovery procedure.

Store approved numeric bench results per release with the paired firmware and server revisions, profile, contract and fixtures, scenario, denominator, failures, p50, nearest-rank p95, p99, maximum and matched frozen-baseline deltas. Use the [measurement contract](../../mikrobi-server/docs/MIGRATION.md#measurement-contract) to separate cohorts and label estimates and unavailable observations. Any regression on a matched scorecard measure, any absolute gate failure or any missing required evidence blocks release. Rerun affected checks after a fix and preserve previous results. [Device scorecard](SCORECARD.md)

## Cleanup every two waves

Reserve a dedicated joint review session before closing W1, W3, W5 and W7. Check for duplicate logic, unnecessary abstractions, dead paths and stale TODOs. Compare includes, dependency edges, HAL signatures, task/buffer ownership and source manifests with the frozen architecture. Recheck resource budgets, negative tests, dependency pins, licenses and notices. Rerun affected gates after cleanup and open scoped follow-up or contract-change tasks for findings that need separate work. [Joint schedule](../../mikrobi-server/docs/SCHEDULE.md#quality-cleanup-sessions)

## Task definition of done

1. Record the task ID, prerequisites, owned paths, build/contract revisions and any approved contract change.
2. Land acceptance tests with the change, including applicable failure, cancellation and isolation cases. Provide deliberate-break or mutation evidence for changed critical paths.
3. Pass every applicable CI gate and obtain different-model approval on the reviewed diff. Link allowlisted results and list commands run.
4. Record affected licenses and notices, applicable bench and scorecard results with baseline deltas, and the tested undo procedure. Identify any later-wave evidence with its task and keep the gate open. Close the task only when its own acceptance criteria pass.
