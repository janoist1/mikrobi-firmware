"""FW-050. Offline contract checks, no serial driver or server checkout."""

from contextlib import redirect_stderr, redirect_stdout
from hashlib import sha256
from io import BytesIO, StringIO
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools import bench
from tools.trace import contract

FIXTURES = ROOT / "tests/harness/contract"
TARGET = dict(target="host_sim", previous=1, recovery=True, exclusive=True, approved=True, operator=7)


class BenchTest(unittest.TestCase):
    def test_contract_digests(self):
        lock = FIXTURES / "lock.json"
        self.assertEqual(sha256(lock.read_bytes()).hexdigest(), "6bbb04b0c92767dba887547505740c159b3ffd05ac473888e13257dddde6f619")
        metadata = json.loads(lock.read_bytes())
        self.assertIn("v1_manifest_digest", metadata.keys())
        self.assertNotIn("voice_digest", metadata.keys())
        self.assertEqual(metadata["source"], "mikrobi-server")
        self.assertEqual(metadata["metric_revision"], contract.REVISION)
        inventory = {str(p.relative_to(ROOT)) for p in FIXTURES.rglob("*")
                     if p.is_file() and p != lock}
        inventory.update(f"tools/trace/contract/{name}" for name in contract.DIGESTS)
        self.assertEqual(inventory, set(metadata["files"]))
        for name, digest in metadata["files"].items():
            self.assertEqual(sha256((ROOT / name).read_bytes()).hexdigest(), digest, name)

        # Each device vector belongs to one machine or has an explicit exclusion.
        table = json.loads((ROOT / "tests/FW-050/coverage.json").read_bytes())
        actual = []
        for file, name, route in table:
            self.assertTrue(route in ("Turn", "Resume") or " needs " in route, name)
            actual.append((file, name))
        expected = [(p.stem, v["id"]) for p in (FIXTURES / "v1/vectors").glob("*.json")
                    for v in json.loads(p.read_bytes())["vectors"] if v["direction"] == "S->D"]
        self.assertCountEqual(actual, expected)

    def cli(self, *args, status=0):
        with redirect_stdout(StringIO()) as out, redirect_stderr(StringIO()) as err:
            self.assertEqual(bench.main(list(args)), status)
        self.assertEqual(err.getvalue(), "")
        if status:
            self.assertEqual(out.getvalue(), "")
            return None
        return json.loads(out.getvalue())

    def test_default_is_offline(self):
        with patch.object(bench, "preflight", side_effect=AssertionError), \
                patch.object(bench, "authorize", side_effect=AssertionError):
            records = self.cli()
        self.assertEqual(records, self.cli("--dry-run"))
        self.assertEqual(len(records), 1)
        record, = records
        contract.validate(record)
        example = json.loads((FIXTURES / "metrics/examples/wake.json").read_bytes())
        self.assertEqual(record["environment"], example["record"]["environment"])
        self.assertEqual(record["markers"].keys(), {"device"})
        marks = record["markers"]["device"]
        self.assertEqual(marks["device_first_uplink_write"] - marks["device_wake_detected"],
                         example["expected_row"]["median_us"])

    def test_capture_requires_both_checks(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "target.json"
            args = ("--capture", "--target", str(path))
            approved = (*args, "--operator-token", "7")
            with patch.object(bench, "diagnostics", side_effect=AssertionError):
                self.cli("--capture", status=2)
                self.cli(*approved, status=2)
                path.write_text(json.dumps(TARGET))
                self.cli(*args, status=2)
                self.cli(*args, "--operator-token", "8", status=2)
                self.cli("--target", str(path), status=2)
                self.cli(*approved, "unrecognized", status=2)
                for key, value in (("approved", 1), ("exclusive", False), ("recovery", False),
                                   ("target", "unapproved"), ("operator", True), ("previous", 0)):
                    path.write_text(json.dumps(TARGET | {key: value}))
                    self.cli(*approved, status=2)
                path.write_text('{"extra":42,' + json.dumps(TARGET)[1:])
                self.cli(*approved, status=2)
                path.write_text('{"approved":false,' + json.dumps(TARGET)[1:])
                self.cli(*approved, status=2)
                path.write_text("invalid")
                self.cli(*approved, status=2)
                path.write_text(json.dumps(TARGET))
                wrong = path.with_suffix(".txt")
                wrong.write_text(json.dumps(TARGET))
                self.cli("--capture", "--target", str(wrong), "--operator-token", "7", status=2)
                self.cli("--capture", "--target", directory, "--operator-token", "7", status=2)
                link = path.with_name("link.json")
                link.symlink_to(path)
                self.cli("--capture", "--target", str(link), "--operator-token", "7", status=2)
            self.assertEqual(self.cli(*approved), self.cli())

    def test_capture_is_closed_and_counts_each_attempt(self):
        data = BytesIO(b"unlisted=42\n")
        records = bench.diagnostics([data, BytesIO()])
        self.assertFalse(data.closed)
        self.assertEqual([r["attempt"] for r in records], [1, 2])
        for record in records:
            contract.validate(record)
            self.assertEqual(record["outcome"], "failed")
            self.assertEqual(record["counters"]["unpaired_attempts"], 1)
            self.assertNotIn("unlisted", json.dumps(record))
        with patch.object(bench, "diagnostics", return_value=[records[0] | {"unlisted": 42}]):
            self.cli(status=2)
