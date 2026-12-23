"""FW-007. The device report, as tests/FW-007 prints it, against the parser and the registry."""

from io import BytesIO
import json
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_trace import ENVIRONMENT
from tools.trace import capture, contract

LINES = (ROOT / "tests/FW-007/report.txt").read_bytes().splitlines(keepends=True)
TURNS = [json.loads(line) for line in LINES if line.startswith(b'{"attempt"')]
# The LATENCY line of a turn stands right before its JSON. An incomplete turn has none.
LATENCY = {json.loads(line)["attempt"]: before for before, line in zip(LINES, LINES[1:])
           if before.startswith(b"LATENCY")}


def joined(turn, **options):
    """What the harness does: the line of one turn through the parser, then its native marks."""
    lines = LATENCY.get(turn["attempt"], b"")
    record = capture(BytesIO(lines)).record(
        run=1, attempt=turn["attempt"], ordinal=turn["attempt"], origin=turn["origin"],
        outcome=turn.get("outcome"), environment=ENVIRONMENT, **options)
    parsed = record["markers"]["device"]
    if not turn["incomplete"]:  # Otherwise the empty marks of the parser stay, and no latency.
        record["markers"] = turn["markers"]
    record["counters"] |= turn["counters"]
    contract.validate(record)
    return record, parsed


class DiagnosticsTest(unittest.TestCase):
    def test_turn(self):
        record, parsed = joined(TURNS[1], cohort="warm")
        self.assertEqual((record["outcome"], record["phase"]), ("ok", "playout"))
        self.assertNotIn("unpaired_attempts", record["counters"])
        marks = record["markers"]["device"]
        # Both lines tell the same story, one in milliseconds.
        origin = marks["device_wake_detected"]
        for name, offset in parsed.items():
            if offset is not None:
                self.assertEqual(offset, 1 + (marks[name] - origin) // 1000 * 1000)
        # End of speech as the local VAD reports it to the first DMA progress of the reply. Not the
        # sound: see "End of speech to the first sound" in docs/evidence/FW-007.md.
        self.assertEqual(marks["device_tx_progress"] - marks["device_vad_ended"], 1_150_000)
        self.assertEqual(record["counters"]["underruns"], 2)
        self.assertEqual(record["counters"]["clipped_prefixes"], 0)
        self.assertIsNone(record["counters"]["drops"])  # Nobody watched it.

    def test_abort_and_loss(self):
        record, parsed = joined(TURNS[2], cohort="abort")
        self.assertEqual((record["outcome"], record["phase"]), ("cancelled", "abort"))
        self.assertEqual(parsed["device_first_uplink_write"], 98_001)
        marks = record["markers"]["device"]
        self.assertEqual(marks["device_abort_output_dropped"] - marks["device_abort_received"], 20_000)
        self.assertIsNone(marks["device_abort_turn_fenced"])

    def test_incomplete_turn_gives_no_latency(self):
        self.assertEqual([turn["incomplete"] for turn in TURNS], [False, False, False, True])
        self.assertIsNotNone(TURNS[3]["markers"]["device"]["device_listen_started"])
        self.assertNotIn(TURNS[3]["attempt"], LATENCY)
        record, parsed = joined(TURNS[3], cohort="button")
        self.assertEqual(record["counters"]["unpaired_attempts"], 1)
        self.assertEqual(set(record["markers"]["device"].values()) | set(parsed.values()), {None})
        self.assertEqual(record["outcome"], "failed")
        self.assertIsNone(record["counters"]["underruns"])

    def test_boot(self):
        turn = TURNS[0]
        record = capture(BytesIO()).record(
            run=1, attempt=1, ordinal=1, origin="boot", cohort="boot_known_network",
            outcome=turn["outcome"], environment=ENVIRONMENT)
        self.assertEqual(turn["markers"]["device"].keys(), record["markers"]["device"].keys())
        contract.validate(record | {"markers": turn["markers"]})

    def test_every_name_is_registered(self):
        source = (ROOT / "components/diagnostics/report.cpp").read_text()
        table = re.search(r"event_names\{(.*?)\};", source, re.DOTALL)[1]
        names = ["device_" + name for name in re.findall(r'"(\w+)"', table)]
        self.assertEqual(names, [name for name in contract.REGISTRY["events"] if name.startswith("device_")])
        header = (ROOT / "components/diagnostics/include/mikrobi/diagnostics/events.hpp").read_text()
        for kind, table in (("Event", "event_names"), ("Count", "count_names")):
            values = re.findall(r"^    (\w+),$", re.search(rf"enum class {kind} .*?\}};", header, re.DOTALL)[0],
                                re.MULTILINE)
            printed = re.search(rf"{table}\{{(.*?)\}};", source, re.DOTALL)[1]
            self.assertEqual(values, re.findall(r'"(\w+)"', printed))

    def test_resources(self):
        trace = capture(BytesIO(b"".join(line for line in LINES if not line.startswith(b"LATENCY"))))
        self.assertEqual(trace.window(1).busy_percent, (75.0, 40.0))
        self.assertEqual(trace.heaps[0]["internal_free_bytes"], 95 * 1024)
        self.assertEqual(trace.heaps[0]["internal_dma_largest_bytes"], 32 * 1024)
        counters = {}
        for line in LINES:
            if line.startswith(b'{"counters"'):
                counters |= json.loads(line)["counters"]
        self.assertEqual(counters["internal_minimum_bytes"], 40 * 1024)
        self.assertEqual(counters["stack_minimum_headroom_bytes"], 620)
        record, _ = joined(TURNS[1], cohort="warm")
        record["counters"] = counters
        contract.validate(record)

    def test_release_has_no_console(self):
        option = "CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS"
        profiles = {name: (ROOT / f"profiles/base/{name}.defaults").read_text().splitlines()
                    for name in ("common", "release", "diagnostic")}
        self.assertIn(option + "=y", profiles["diagnostic"])
        self.assertFalse([line for name in ("common", "release") for line in profiles[name] if option in line])
        source = (ROOT / "main/diagnostics/native_diagnostics.cpp").read_text()
        developer, release = source.split("\n#else\n")
        self.assertIn(f"\n#if {option}\n", developer)
        self.assertNotIn("usb_serial_jtag", developer.split(f"#if {option}")[0] + release)


if __name__ == "__main__":
    unittest.main()
