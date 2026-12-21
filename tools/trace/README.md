# FW-002 device trace probe

Use Python 3.12 from the repository root. The harness owns a blocking binary reader for **one attempt** and supplies its approved PR-001 environment and numeric aliases. A reset requires a new run. The probe opens no device and writes no output. See [the synthetic examples](../../tests/quality/test_trace.py).

```python
from tools.trace import capture

trace = capture(reader)
record = trace.record(run=1, attempt=2, ordinal=2, origin="resume",
                      cohort="automatic_resume", environment=environment)
```

Only `record` is for export. The pinned [registry and SHA-256 values](contract/__init__.py) come from PR-001. Keep both JSON files byte-identical to the same reviewed server revision. Never refresh them during CI.

- LF or CRLF terminates a line of at most 4096 bytes including the terminator. The probe counts discarded bytes locally. Incomplete lines, arbitrary prefixes, task names, free text and partial matches are discarded.
- Supply the expected wake, button or resume origin. A missing, conflicting or ambiguous report counts as one unpaired attempt. Legacy elapsed milliseconds become one-based microsecond offsets. The legacy listen marker follows the start command. An abort indicates cancellation but supplies no abort timestamp. A turn with TTS stop defaults to `ok` for the report. Pass the observed attempt `outcome` separately when known, including failures despite completed timing. Boot and health probes require an explicit outcome.
- The heap record reports the lowest observed free space and smallest observed largest block independently per capability. Inspect `trace.heaps` for the individual snapshots. Internal minimum uses the command-local reading when present, otherwise the legacy lifetime minimum. Legacy DMA and PSRAM minima remain null.
- The legacy console lacks CPU snapshots. FW-002 uses this synthetic diagnostic input pending FW-007. Each complete snapshot occupies one line with zero or more numeric task pairs.

```text
cpu: wall_us 500, idle0_us 4294867296, idle1_us 10 | task 7 4294917296 | task 8 100
cpu: wall_us 1000500, idle0_us 150000, idle1_us 600010 | task 9 25000 | task 7 150000
```

Wall time is independent monotonic microseconds. Idle and task runtimes are unsigned 32-bit microseconds. Each task number identifies a single lifetime starting at zero. A deleted task has no final reading. Pair the first snapshot with one exactly 1 or 5 seconds later. For these lines `trace.window(1).busy_percent` is (75, 40) and `task_percent(7)` is 20. Use `seconds=1, task=7` on `record` to include that task's delta. The registry permits one task delta per attempt. Percentages, task numbers and dropped-byte counts stay local.
