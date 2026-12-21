# FW-002 device trace probe

Use Python 3.12 from the repository root. The harness owns a blocking binary reader for **one attempt** and supplies its approved PR-001 environment and numeric aliases. A reset requires a new run. The probe opens no device and writes no output. See [the synthetic examples](../../tests/quality/test_trace.py).

```python
from tools.trace import capture

trace = capture(reader)
record = trace.record(run=1, attempt=2, ordinal=2, origin="resume",
                      cohort="automatic_resume", environment=environment)
```

Only `record` is for export. The pinned [registry and SHA-256 values](contract/__init__.py) come from PR-001. Keep both JSON files byte-identical to the same reviewed server revision. Never refresh them during CI.

- LF or CRLF terminates a line of at most 4096 bytes including the terminator. One literal `robot>` prompt with an optional space may precede a LATENCY report or its ESP log prefix. Incomplete lines, arbitrary prefixes, task names, free text and partial matches count only toward discarded bytes.
- Supply the expected wake, button or resume origin. Pass `min_device_ms` to `trace.record` when the harness knows the earliest acceptable start of the turn in ESP log time on this boot. The probe subtracts the longest elapsed stamp from the report time and excludes earlier and undated reports before pairing. The inclusive bound and `Turn.log_ms` stay local. A turn that began earlier but idled before its report can still pass the bound. Without a usable bound, the harness must isolate the input between attempts. Start a new run at a reset or clock wrap.
- A missing, conflicting or ambiguous report counts as one unpaired attempt. The next wake or button can flush the previous abort, so only the abort cohort can claim an abort report. An explicit `outcome` always wins. Otherwise abort defaults to `cancelled`, missing stop to `failed` and TTS stop with PCM submission to `ok`. Supply an outcome for TTS stop without PCM, boot and health probes.
- Legacy elapsed milliseconds become one-based microsecond offsets. The listen marker follows the start command. Only the resume interval requires listen at or before upload. Neither abort timing nor playback drain is inferred.
- The heap record reports the lowest observed free space and smallest observed largest block independently per capability. With a command-local minimum, the internal low water is the least of all command minima and observed internal free readings. Otherwise it is null. The since-boot minimum stays in `trace.heaps` as `internal_lifetime_minimum_bytes`. Legacy DMA and PSRAM minima remain null.
- The legacy console lacks CPU snapshots. FW-002 uses this synthetic diagnostic input pending FW-007. Each complete snapshot occupies one line with zero or more numeric task pairs.

```text
cpu: wall_us 500, idle0_us 4294867296, idle1_us 10 | task 7 4294917296 | task 8 100
cpu: wall_us 1000500, idle0_us 150000, idle1_us 600010 | task 9 25000 | task 7 150000
```

Wall time is independent monotonic microseconds. Idle and task runtimes are unsigned 32-bit microseconds. Each task number identifies a single lifetime starting at zero. A deleted task has no final reading.

Pair the first snapshot with the endpoint nearest 1 or 5 seconds, choosing the earlier endpoint on a tie. Accept ±10% inclusive. Export the measured wall delta and use it for all percentages. Clamp idle and task deltas up to 10 µs over wall time to the wall delta to allow for separate counter reads. Larger overshoots leave that counter null.

For these lines `trace.window(1).busy_percent` is (75, 40) and `task_percent(7)` is 20. Use `seconds=1, task=7` on `record` to include that task's delta. The registry permits one task delta per attempt. Percentages, task numbers and dropped-byte counts stay local.
