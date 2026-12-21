"""Synthetic FW-002 capture and reduction contracts. No device or server checkout."""

from contextlib import redirect_stderr, redirect_stdout
from hashlib import sha256
from io import BytesIO, StringIO
import json
from pathlib import Path
import runpy
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.trace import capture, contract


ENVIRONMENT = {
    "block": 1, "fixture_id": 4, "corpus_revision": "corpus-v1.0-proposed",
    "firmware_revision": 1, "server_revision": 1, "model_manifest_revision": 1,
    "build_profile": "sim", "board": "host_sim", "server_host": "host",
    "slot_role": "sim", "provider_class": "double", "power_mode": "host",
    "signal_band": "sim", "link_cohort": "sim", "route_class": "loopback",
    "display": "sim", "load": "isolated", "source_distance": "sim",
    "input_level": "sim", "output_level": "sim", "endpoint_mode": "automatic",
    "turn_length": "short", "capture_state": "clean_eligible",
}
WAKE = (
    b"LATENCY reason=turn wake=0 button=- resume=- open=1 opened=6 listen=8 "
    b"up1=60 tts_start=110 down1=175 pcm1=182 tts_stop=300\n"
)
ABORT = (
    b"LATENCY reason=abort wake=- button=0 resume=- open=- opened=- listen=10 "
    b"up1=12 tts_start=- down1=- pcm1=- tts_stop=-\n"
)
RESUME = (
    b"LATENCY reason=turn wake=- button=- resume=0 open=- opened=- listen=5 "
    b"up1=93 tts_start=100 down1=110 pcm1=112 tts_stop=200\n"
)
MEM = b"internal: free 900, min 20, largest 600 | dma free 400, largest 350 | psram free 5000, largest 4000\n"
PEAK = b"internal: free 500, min 20, largest 200 | dma free 240, largest 80 | psram free 4000, largest 3000\n"
START = b"cpu: wall_us 500, idle0_us 4294867296, idle1_us 10 | task 7 4294917296 | task 8 100\n"
SECOND = b"cpu: wall_us 1000500, idle0_us 150000, idle1_us 600010 | task 9 25000 | task 7 150000\n"
FIFTH = b"cpu: wall_us 5000500, idle0_us 1900000, idle1_us 1000010 | task 7 450000\n"


def record(data, **options):
    args = dict(run=1, attempt=2, ordinal=2, origin="wake", cohort="cold", environment=ENVIRONMENT)
    return capture(BytesIO(data)).record(**(args | options))


class TraceTest(unittest.TestCase):
    def test_pinned_contract(self):
        for name, digest in contract.DIGESTS.items():
            raw = Path(contract.__file__).with_name(name).read_bytes()
            self.assertEqual(sha256(raw).hexdigest(), digest)
            self.assertEqual(json.loads(raw)["revision"], "metrics-v1.0")
        self.assertEqual(set(contract.DIGESTS), {"metrics.v1.json", "intervals.v1.json"})

    def test_digest_on_import(self):
        read = Path.read_bytes
        for name in contract.DIGESTS:
            def altered(path):
                return read(path) + (b" " if path.name == name else b"")

            with self.subTest(name=name), patch.object(Path, "read_bytes", altered):
                with self.assertRaisesRegex(ValueError, "digest mismatch"):
                    runpy.run_path(contract.__file__)

    def test_numeric_bounds(self):
        for line in (
            WAKE.replace(b"wake=0", b"wake=1"),
            MEM.replace(b"free 900", b"free 4294967296"),
            START.replace(b"task 8 100", b"task 8 4294967296"),
        ):
            with self.subTest(size=len(line)):
                self.assertEqual(capture(BytesIO(line)).dropped_bytes, len(line))

    def test_one_turn(self):
        line = b"\x1b[0;32mI (201) LatencyTrace: " + WAKE[:-1] + b"\x1b[0m\r\n"
        turn = capture(BytesIO(line)).turns[0]
        self.assertEqual(turn.legacy_ms["opened"] - turn.legacy_ms["open"], 5)
        self.assertEqual(turn.legacy_ms["tts_stop"], 300)
        result = record(line)
        self.assertEqual((result["outcome"], result["phase"]), ("ok", "playout"))
        marks = result["markers"]["device"]
        self.assertEqual(marks["device_wake_detected"], 1)
        self.assertEqual(marks["device_first_uplink_write"], 60001)
        self.assertEqual(marks["device_first_downlink_accepted"], 175001)
        self.assertEqual(marks["device_first_pcm_submitted"], 182001)
        self.assertIsNone(marks["device_playback_drained"])
        self.assertEqual(set(result["markers"]), {"device"})

    def test_abort(self):
        result = record(ABORT, origin="button", cohort="abort")
        self.assertEqual((result["outcome"], result["phase"]), ("cancelled", "abort"))
        marks = result["markers"]["device"]
        self.assertEqual(marks["device_button_received"], 1)
        self.assertEqual(marks["device_first_uplink_write"], 12001)
        self.assertIsNone(marks["device_first_pcm_submitted"])
        self.assertIsNone(marks["device_abort_received"])
        self.assertIsNone(marks["device_abort_local_work_stopped"])

    def test_previous_abort(self):
        old = WAKE.replace(b"reason=turn", b"reason=abort").replace(b"tts_stop=300", b"tts_stop=-")
        for outcome in (None, "failed", "expired"):
            with self.subTest(outcome=outcome):
                result = record(old, cohort="warm", outcome=outcome)
                self.assertEqual(result["outcome"], outcome or "failed")
                self.assertEqual(result["counters"].get("unpaired_attempts"), 1)
                self.assertTrue(all(v is None for v in result["markers"]["device"].values()))

    def test_abort_outcome(self):
        result = record(ABORT, origin="button", cohort="abort", outcome="failed")
        self.assertEqual(result["outcome"], "failed")
        self.assertEqual(result["markers"]["device"]["device_first_uplink_write"], 12001)

    def test_report_lower_bound(self):
        # WAKE spans 300 ms, so its turn began at or before the report time less 300 ms.
        old = b"I (1299) LatencyTrace: " + WAKE
        current = b"I (1300) LatencyTrace: " + WAKE.replace(b"up1=60", b"up1=70")
        self.assertEqual(capture(BytesIO(old)).turns[0].log_ms, 1299)
        for data in (old, WAKE):
            result = record(data, min_device_ms=1000)
            self.assertEqual(result["outcome"], "failed")
            self.assertEqual(result["counters"].get("unpaired_attempts"), 1)
            self.assertIsNone(result["markers"]["device"]["device_first_uplink_write"])
        self.assertEqual(record(old + current, min_device_ms=1000), record(current))
        self.assertEqual(record(current), record(current.split(b": ")[1]))

    def test_no_pcm_outcome(self):
        silent = WAKE.replace(b"down1=175 pcm1=182", b"down1=- pcm1=-")
        with self.assertRaisesRegex(ValueError, "outcome"):
            record(silent)
        self.assertEqual(record(silent, outcome="empty")["outcome"], "empty")

    def test_console_prompt(self):
        for prefix in (b"robot>", b"robot> I (200) LatencyTrace: "):
            self.assertEqual(record(prefix + WAKE), record(WAKE))
        for prefix in (b"other>", b"robot>robot>", b"robot> private-example "):
            self.assertEqual(capture(BytesIO(prefix + WAKE)).dropped_bytes, len(prefix + WAKE))

    def test_resume(self):
        result = record(RESUME, origin="resume", cohort="automatic_resume")
        marks = result["markers"]["device"]
        self.assertEqual(marks["device_resume_requested"], 1)
        self.assertEqual(marks["device_first_uplink_write"] - marks["device_listen_started"], 88000)
        self.assertNotIn("device_wake_detected", marks)

    def test_missing_end(self):
        result = record(WAKE.replace(b"tts_stop=300", b"tts_stop=-"))
        self.assertEqual(result["outcome"], "failed")
        self.assertEqual(result["markers"]["device"]["device_first_pcm_submitted"], 182001)
        self.assertIsNone(result["markers"]["device"]["device_playback_drained"])
        missing = record(b"")
        self.assertEqual(missing["outcome"], "failed")
        self.assertIsNone(missing["markers"]["device"]["device_wake_detected"])
        cancelled = record(b"", origin="button", cohort="abort", outcome="cancelled")
        self.assertIsNone(cancelled["markers"]["device"]["device_abort_turn_fenced"])
        self.assertEqual(cancelled["outcome"], "cancelled")

    def test_equal_offsets(self):
        data = RESUME.replace(b"up1=93", b"up1=5")
        marks = record(data, origin="resume", cohort="automatic_resume")["markers"]["device"]
        self.assertEqual(marks["device_listen_started"], 5001)
        self.assertEqual(marks["device_first_uplink_write"], marks["device_listen_started"])
        self.assertEqual(capture(BytesIO(data.replace(b"up1=5", b"up1=4"))).turns, [])

    def test_early_wake_upload(self):
        marks = record(WAKE.replace(b"listen=8", b"listen=80"))["markers"]["device"]
        self.assertEqual(marks["device_wake_detected"], 1)
        self.assertEqual(marks["device_first_uplink_write"], 60001)

    def test_attempt_isolation(self):
        trace = capture(BytesIO(WAKE + ABORT + RESUME))
        self.assertEqual([turn.origin for turn in trace.turns], ["wake", "button", "resume"])
        self.assertIsNone(trace.turns[1].marks["device_first_pcm_submitted"])
        for data in (WAKE + RESUME, ABORT, WAKE.replace(b"button=-", b"button=0")):
            result = record(data)
            self.assertEqual(result["counters"].get("unpaired_attempts"), 1)
            self.assertIsNone(result["markers"]["device"]["device_first_uplink_write"])

    def test_allocator_peak(self):
        trace = capture(BytesIO(MEM + PEAK + MEM))
        self.assertEqual([h["internal_free_bytes"] for h in trace.heaps], [900, 500, 900])
        counters = record(WAKE + MEM + PEAK + MEM)["counters"]
        for cap, expected in {
            "internal": (500, None, 200), "internal_dma": (240, None, 80),
            "psram": (4000, None, 3000),
        }.items():
            actual = tuple(counters[f"{cap}_{key}_bytes"] for key in ("free", "minimum", "largest"))
            self.assertEqual(actual, expected)

    def test_command_minimum(self):
        local = b"bags: internal min during command 100, now 830\n"
        counters = record(MEM + local + MEM + WAKE)["counters"]
        self.assertEqual(counters["internal_minimum_bytes"], 100)
        self.assertEqual(counters["internal_free_bytes"], 830)

    def test_sample_below_command_minimum(self):
        sample = MEM.replace(b"free 900, min 20, largest 600", b"free 50, min 20, largest 40")
        local = b"bags: internal min during command 100, now 830\n"
        for data in (sample + local, local + sample):
            counters = record(data + WAKE)["counters"]
            self.assertEqual(counters["internal_free_bytes"], 50)
            self.assertEqual(counters["internal_minimum_bytes"], 50)

    def test_lifetime_minimum(self):
        self.assertIsNone(record(MEM + WAKE)["counters"]["internal_minimum_bytes"])
        self.assertEqual(capture(BytesIO(MEM)).heaps[0]["internal_lifetime_minimum_bytes"], 20)

    def test_cpu_wrap(self):
        sample = capture(BytesIO(START + SECOND)).window(1)
        self.assertEqual(sample.busy_percent, (75, 40))
        self.assertEqual(sample.task_percent(7), 20)
        counters = record(WAKE + START + SECOND, task=7)["counters"]
        self.assertEqual(counters["cpu_wall_delta_us"], 1000000)
        self.assertEqual(counters["cpu_task_delta_us"], 200000)
        self.assertEqual(counters["cpu_core0_idle_delta_us"], 250000)
        self.assertEqual(counters["cpu_core1_idle_delta_us"], 600000)

    def test_five_seconds(self):
        data = START + SECOND + FIFTH
        sample = capture(BytesIO(data)).window(5)
        self.assertEqual(sample.busy_percent, (60, 80))
        self.assertEqual(sample.task_percent(7), 10)
        counters = record(data + WAKE, seconds=5, task=7)["counters"]
        self.assertEqual(counters["cpu_wall_delta_us"], 5000000)
        self.assertEqual(counters["cpu_task_delta_us"], 500000)

    def test_window_jitter(self):
        for seconds, end, idle, task in ((1, SECOND, 250000, 200000), (5, FIFTH, 2000000, 500000)):
            target = seconds * 1_000_000
            limit = target // 10
            for shift in (-limit - 1, -limit, -1, 1, limit, limit + 1):
                with self.subTest(seconds=seconds, shift=shift):
                    wall = target + shift
                    data = START + end.replace(str(target + 500).encode(), str(wall + 500).encode())
                    window = capture(BytesIO(data)).window(seconds)
                    counters = record(data + WAKE, seconds=seconds, task=7)["counters"]
                    if abs(shift) > limit:
                        self.assertIsNone(counters["cpu_wall_delta_us"])
                        self.assertIsNone(window.task_percent(7))
                        continue
                    self.assertEqual(counters["cpu_wall_delta_us"], wall)
                    self.assertAlmostEqual(window.busy_percent[0], 100 * (wall - idle) / wall)
                    self.assertAlmostEqual(window.task_percent(7), 100 * task / wall)

    def test_nearest_endpoint(self):
        earlier = SECOND.replace(b"1000500", b"950500")
        later = SECOND.replace(b"1000500", b"1000501")
        self.assertEqual(capture(BytesIO(START + earlier + later)).window(1).wall, 1_000_001)

    def test_counter_skew(self):
        for skew in (2, 10, 11):
            data = START + SECOND.replace(b"150000,", str(900000 + skew).encode() + b",").replace(
                b"task 7 150000", b"task 7 " + str(950000 + skew).encode()
            )
            window = capture(BytesIO(data)).window(1)
            expected = 1_000_000 if skew <= 10 else None
            counters = record(data + WAKE, task=7)["counters"]
            self.assertEqual(counters["cpu_core0_idle_delta_us"], expected)
            self.assertEqual(counters["cpu_task_delta_us"], expected)
            self.assertEqual(window.busy_percent, (0 if skew <= 10 else None, 40))

    def test_task_lifetimes(self):
        sample = capture(BytesIO(START + SECOND)).window(1)
        self.assertEqual(sample.tasks, {7: 200000, 8: None, 9: 25000})
        self.assertEqual(sample.task_percent(9), 2.5)
        self.assertIsNone(sample.task_percent(8))
        self.assertIsNone(record(START + SECOND + WAKE, task=8)["counters"]["cpu_task_delta_us"])

    def test_missing_snapshot(self):
        for data in (START, START + FIFTH, START + SECOND + SECOND, SECOND + START):
            sample = capture(BytesIO(data)).window(1)
            self.assertEqual(sample.busy_percent, (None, None))
            self.assertIsNone(sample.task_percent(7))
            self.assertIsNone(record(data + WAKE)["counters"]["cpu_wall_delta_us"])
        invalid = SECOND.replace(b"150000,", b"1500000,")
        self.assertEqual(capture(BytesIO(START + invalid)).window(1).busy_percent, (None, 40))

    def test_legacy_unknown(self):
        result = record(MEM, origin="boot", cohort="boot_unreachable", outcome="failed")
        self.assertIsNone(result["markers"]["device"]["device_reset"])
        self.assertIsNone(result["markers"]["device"]["device_wake_ready"])
        for field in ("wall", "task", "core0_idle", "core1_idle"):
            self.assertIsNone(result["counters"][f"cpu_{field}_delta_us"])

    def test_capture_filter(self):
        garbage = (
            b"private-example\xff\x00\n" + b"private-example " + WAKE
            + WAKE[:-1] + b" private-example\n" + MEM[:-1] + b"\x00\n"
            + START.replace(b"task 8", b"task 7") + START.replace(b"10 |", b"4294967296 |")
            + b"x" * 8192 + WAKE + b"private-example\r" + WAKE
            + WAKE.replace(b"60 ", b"999999999 ") + WAKE.replace(b"60 ", b"9" * 5000 + b" ")
        )
        reader = BytesIO(garbage + RESUME + WAKE[:-1])
        output = StringIO()
        with redirect_stdout(output), redirect_stderr(output):
            trace = capture(reader)
        self.assertEqual(output.getvalue(), "")
        self.assertFalse(reader.closed)
        self.assertEqual(trace.dropped_bytes, len(garbage) + len(WAKE) - 1)
        self.assertEqual([t.origin for t in trace.turns], ["resume"])
        self.assertFalse(trace.heaps)
        self.assertFalse(trace.snapshots)
        self.assertNotIn("private-example", repr(trace))

    def test_reader_failure(self):
        class Fault(BytesIO):
            def readline(self, limit):
                raise OSError("private-example")

        with self.assertRaises(OSError) as error:
            capture(Fault())
        self.assertNotIn("private-example", str(error.exception))
        self.assertTrue(error.exception.__suppress_context__)

    def test_record_privacy(self):
        for options in (
            {"run": True}, {"attempt": 0}, {"ordinal": 2**31},
            {"cohort": "private-example"}, {"cohort": "wake_display_dim"},
            {"environment": ENVIRONMENT | {"private-example": 1}},
            {"environment": ENVIRONMENT | {"board": "private-example"}},
            {"environment": {}}, {"origin": "private-example"},
        ):
            with self.assertRaises(ValueError) as error:
                record(WAKE, **options)
            self.assertNotIn("private-example", str(error.exception))
        env = ENVIRONMENT.copy()
        result = record(WAKE, environment=env)
        env["board"] = "private-example"
        self.assertNotIn("private-example", json.dumps(result))

    def test_device_contract(self):
        result = record(WAKE + MEM + START + SECOND, task=7)
        self.assertEqual(result["revision"], "metrics-v1.0")
        for field in ("ordinal", "attempt", "run", "origin", "environment", "reply_class"):
            self.assertIn(field, result)
        contract.validate(json.loads(json.dumps(result)))
        for changes in (
            {"private-example": 4}, {"counters": {"task": 7}},
            {"counters": {"internal_free_bytes": -1}},
            {"markers": {"device": {"server_abort_received": 5}}},
            {"markers": {"device": {"device_reset": 0}}},
        ):
            with self.assertRaises(ValueError):
                contract.validate(result | changes)
