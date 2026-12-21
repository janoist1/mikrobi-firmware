"""FW-002 synthetic diagnostic snapshots. Legacy firmware has no CPU report."""

from dataclasses import dataclass
import re


@dataclass(frozen=True)
class Snapshot:
    wall: int
    idle: tuple[int, int]
    tasks: dict[int, int]


_PATTERN = re.compile(
    rb"cpu: wall_us ([0-9]{1,12}), idle0_us ([0-9]{1,10}), idle1_us ([0-9]{1,10})"
    rb"((?: \| task [0-9]{1,10} [0-9]{1,10})*)"
)
_MASK = 2**32 - 1
_MAX_SKEW_US = 10


def snapshot(line: bytes) -> Snapshot | None:
    match = _PATTERN.fullmatch(line)
    if not match:
        return None
    wall, idle0, idle1 = map(int, match.groups()[:3])
    if max(idle0, idle1) > _MASK:
        return None
    tasks = {}
    for pair in match[4].split(b" | task ")[1:]:
        number, ticks = map(int, pair.split())
        if number in tasks or max(number, ticks) > _MASK:
            return None
        tasks[number] = ticks
    return Snapshot(wall, (idle0, idle1), tasks)


@dataclass(frozen=True)
class Window:
    wall: int | None
    idle: tuple[int | None, int | None]
    tasks: dict[int, int | None]

    @property
    def busy_percent(self):
        return tuple(None if n is None else 100 * (self.wall - n) / self.wall for n in self.idle)

    def task_percent(self, task):
        delta = self.tasks.get(task)
        return None if delta is None else 100 * delta / self.wall

    def counters(self, task):
        return {
            "cpu_wall_delta_us": self.wall,
            "cpu_task_delta_us": self.tasks.get(task),
            "cpu_core0_idle_delta_us": self.idle[0],
            "cpu_core1_idle_delta_us": self.idle[1],
        }


def measure(snapshots: list[Snapshot], seconds: int) -> Window:
    """Pair from the first snapshot. Reject ambiguous clocks, never extrapolate."""
    if type(seconds) is not int or seconds not in (1, 5):
        raise ValueError("unsupported CPU window")
    unknown = Window(None, (None, None), {})
    if not snapshots or any(a.wall >= b.wall for a, b in zip(snapshots, snapshots[1:])):
        return unknown
    first = snapshots[0]
    target = seconds * 1_000_000
    last = min(snapshots, key=lambda s: abs(s.wall - first.wall - target))
    elapsed = last.wall - first.wall
    if abs(elapsed - target) > target // 10:
        return unknown

    def delta(start, end):
        # Wall and runtime reads need not coincide. Cap small overshoots
        # at one core and leave larger inconsistencies unavailable.
        ticks = (end - start) & _MASK
        return min(ticks, elapsed) if ticks <= elapsed + _MAX_SKEW_US else None

    # A new task starts at zero. A retired task's final reading is unavailable.
    tasks = dict.fromkeys(first.tasks)
    for task, ticks in last.tasks.items():
        tasks[task] = delta(first.tasks.get(task, 0), ticks)
    idle = tuple(delta(a, b) for a, b in zip(first.idle, last.idle))
    return Window(elapsed, idle, tasks)
