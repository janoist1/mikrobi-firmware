"""FW-002. Capture one harness-delimited attempt on one device clock.

Pre: a single owner supplies a blocking binary reader at a line boundary. EOF
ends this attempt. Leave the stream open. Reject incomplete or oversized lines
through the next LF. No rejected bytes survive capture, including in diagnostics.
Post: each accepted LATENCY report is independent. A record requires a unique
matching report for a voice attempt. Missing or ambiguous reports contribute
one unpaired attempt and no inherited markers. Abort never implies drain.
Resource observations belong only to this attempt. A CPU window requires
two complete snapshots on the same monotonic clock exactly 1 or 5 seconds
apart. Task numbers identify lifetimes and are never reused in the window.
The caller assigns aliases and cohort before measurement. Only record() output
is for export. The reader and the environment remain the caller's property.
"""

from dataclasses import dataclass, field
import re
from typing import BinaryIO

from . import contract, cpu

_ORIGINS = {
    "wake": "device_wake_detected",
    "button": "device_button_received",
    "resume": "device_resume_requested",
}
_MARKS = {
    "listen": "device_listen_started",
    "up1": "device_first_uplink_write",
    "down1": "device_first_downlink_accepted",
    "pcm1": "device_first_pcm_submitted",
}
_BOOT = (
    "device_reset", "device_app_entry", "device_first_visible_flush", "device_codec_ready",
    "device_first_clean_pcm", "device_wake_ready", "device_association_complete", "device_hello_complete",
)
_ABORT = tuple(name for name in contract.REGISTRY["events"] if name.startswith("device_abort_"))
_FIELDS = (*_ORIGINS, "open", "opened", "listen", "up1", "tts_start", "down1", "pcm1", "tts_stop")
_LATENCY = re.compile(
    rb"(?:(?:\x1b\[0;32m)?I \([0-9]{1,10}\) LatencyTrace: )?LATENCY reason=(turn|abort)"
    + b"".join(b" " + key.encode() + rb"=(-|[0-9]{1,9})" for key in _FIELDS)
    + rb"(?:\x1b\[0m)?"
)


@dataclass(frozen=True)
class Turn:
    origin: str
    legacy_ms: dict[str, int | None]
    aborted: bool

    @property
    def marks(self):
        names = {_ORIGINS[self.origin]: 1}
        for key, name in _MARKS.items():
            ms = self.legacy_ms[key]
            names[name] = None if ms is None else 1 + ms * 1000
        # The report precedes playback drain. Abort reports have no abort offset.
        names["device_playback_drained"] = None
        if self.aborted:
            names.update(dict.fromkeys(_ABORT))
        return names


def _turn(line):
    match = _LATENCY.fullmatch(line)
    if not match:
        return None
    stamps = {}
    for key, token in zip(_FIELDS, match.groups()[1:], strict=True):
        if token == b"-":
            stamps[key] = None
        elif int(token) <= contract.MAX_MS:
            stamps[key] = int(token)
        else:
            return None
    origins = [key for key in _ORIGINS if stamps[key] is not None]
    if len(origins) != 1 or stamps[origins[0]] != 0:
        return None
    if stamps["listen"] is not None and stamps["up1"] is not None and stamps["up1"] < stamps["listen"]:
        return None
    return Turn(origins[0], stamps, match[1] == b"abort")


_HEAP = re.compile(
    rb"internal: free (\d{1,10}), min (\d{1,10}), largest (\d{1,10})"
    rb" \| dma free (\d{1,10}), largest (\d{1,10}) \| psram free (\d{1,10}), largest (\d{1,10})"
)
_LOCAL = re.compile(rb"(?:bags|https): internal min during command (\d{1,10}), now (\d{1,10})")
_HEAP_KEYS = tuple(
    f"{cap}_{metric}_bytes"
    for cap in ("internal", "internal_dma", "psram")
    for metric in ("free", "minimum", "largest")
)


def _heap(line):
    if match := _HEAP.fullmatch(line):
        keys = [key for key in _HEAP_KEYS if key not in ("internal_dma_minimum_bytes", "psram_minimum_bytes")]
    elif match := _LOCAL.fullmatch(line):
        keys = ["internal_minimum_bytes", "internal_free_bytes"]
    else:
        return None
    sample = dict(zip(keys, map(int, match.groups()), strict=True))
    return sample if max(sample.values()) < 2**32 else None


@dataclass
class Trace:
    turns: list[Turn] = field(default_factory=list)
    heaps: list[dict[str, int]] = field(default_factory=list)
    snapshots: list[cpu.Snapshot] = field(default_factory=list)
    dropped_bytes: int = 0

    def window(self, seconds: int) -> cpu.Window:
        return cpu.measure(self.snapshots, seconds)

    def _low_water(self):
        # Reduce each capability independently. Command minima have a local
        # scope, so a lower lifetime minimum must never mask them.
        lows = {key: min((h[key] for h in self.heaps if key in h), default=None) for key in _HEAP_KEYS}
        local = [h["internal_minimum_bytes"] for h in self.heaps if "internal_largest_bytes" not in h]
        if local:
            lows["internal_minimum_bytes"] = min(local)
        return lows

    def _attempt(self, origin, outcome, counters):
        if origin in ("health_probe", "boot"):
            return dict.fromkeys(_BOOT) if origin == "boot" else {}, "health", outcome
        if type(origin) is not str or origin not in _ORIGINS:
            raise ValueError("unsupported trace origin")
        if len(self.turns) != 1 or self.turns[0].origin != origin:
            counters["unpaired_attempts"] = 1
            marks = dict.fromkeys([_ORIGINS[origin], *_MARKS.values(), "device_playback_drained"])
            return marks, "capture", outcome if outcome is not None else "failed"
        turn = self.turns[0]
        if turn.aborted:
            return turn.marks, "abort", "cancelled"
        if outcome is None:
            outcome = "ok" if turn.legacy_ms["tts_stop"] is not None else "failed"
        return turn.marks, "playout", outcome

    def record(self, *, run, attempt, ordinal, origin, cohort, environment,
               outcome=None, reply_class="unknown", seconds=1, task=None):
        """Export one PR-001 record. Supply observed outcomes for health and boot."""
        counters = self._low_water() | self.window(seconds).counters(task)
        marks, phase, outcome = self._attempt(origin, outcome, counters)
        if cohort == "abort" or outcome == "cancelled":
            marks = dict.fromkeys(_ABORT) | marks
        result = {
            "revision": contract.REVISION, "run": run, "attempt": attempt, "ordinal": ordinal,
            "origin": origin, "cohort": cohort, "reply_class": reply_class,
            "phase": phase, "outcome": outcome, "environment": environment,
            "markers": {"device": marks}, "counters": counters,
        }
        contract.validate(result)
        result["environment"] = environment.copy()
        return result

    def _accept(self, line):
        if turn := _turn(line):
            self.turns.append(turn)
        elif heap := _heap(line):
            self.heaps.append(heap)
        elif snapshot := cpu.snapshot(line):
            self.snapshots.append(snapshot)
        else:
            return False
        return True


def _read(reader):
    try:
        return reader.readline(4096)
    except Exception:
        # A transport exception can include a rejected frame or port identity.
        raise OSError("device trace read failed") from None


def capture(reader: BinaryIO) -> Trace:
    """Parse bounded byte lines. A rejected prefix poisons the entire physical line."""
    trace = Trace()
    discarding = False
    while part := _read(reader):
        complete = part.endswith(b"\n")
        if discarding or not complete or not trace._accept(part[:-1].removesuffix(b"\r")):
            trace.dropped_bytes += len(part)
        discarding = not complete
    return trace
