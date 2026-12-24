"""The hosted jobs together run exactly what tools/ci.sh runs."""

import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]


class HostedTest(unittest.TestCase):
    def test_hosted_jobs_cover_the_whole_gate(self):
        text = (ROOT / ".github/workflows/ci.yml").read_text()
        workflow = yaml.safe_load(text)
        self.assertEqual(workflow[True], {"push": {"branches": ["main", "gate/**"]},
                                          "pull_request": None, "merge_group": None,
                                          "schedule": [{"cron": "17 1 * * *"}],
                                          "workflow_dispatch": None})
        self.assertEqual(workflow["permissions"], {"contents": "read"})
        self.assertNotIn("secrets", text)
        self.assertEqual(list(workflow["jobs"]), ["host"])
        host = workflow["jobs"]["host"]
        presets = sorted(p["name"] for p in json.loads(
            (ROOT / "host/CMakePresets.json").read_text())["configurePresets"] if not p.get("hidden"))

        # Every night and on request the whole matrix, for a change the two jobs that find most.
        def nightly(whole, change):
            return ("${{ fromJSON(contains(fromJSON('[\"schedule\", \"workflow_dispatch\"]'), github.event_name)"
                    f" && '{json.dumps(whole)}' || '{json.dumps(change)}') }}}}")
        self.assertEqual(host["strategy"], {"fail-fast": False, "matrix": {
            "os": nightly(["macos-15", "ubuntu-24.04"], ["ubuntu-24.04"]),
            "preset": nightly(presets, ["host-debug", "host-tsan"])}})
        self.assertFalse({"if", "continue-on-error", "permissions"} & set(host))
        gates = [s for s in host["steps"] if s.get("name") == "Run repository gates"]
        self.assertEqual(gates, [{"name": "Run repository gates",
                                  "run": "tools/ci.sh --preset ${{ matrix.preset }}"}])
        script = (ROOT / "tools/ci.sh").read_text()
        self.assertIn(f"presets=({' '.join(presets)})\n", script)
        for arguments in (["--preset", "host"], ["--preset"], ["--preset", ""], ["host-debug"],
                          ["--preset", "host-debug host-release"], ["--fast", "--preset"]):
            result = subprocess.run(["bash", str(ROOT / "tools/ci.sh"), *arguments],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2, arguments)

    def test_presets_run_every_stage(self):
        def run(*arguments):
            with tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                for folder in ("tools", "host", "bin", ".venv/bin"):
                    (root / folder).mkdir(parents=True)
                (root / "tools/ci.sh").write_bytes((ROOT / "tools/ci.sh").read_bytes())
                for tool in ("bin/python3.12", "bin/uv", "bin/cppcheck", ".venv/bin/python", ".venv/bin/cmake"):
                    (root / tool).write_text(f'#!/bin/sh\necho "{tool} $*" >> "{root}/log"\n')
                    (root / tool).chmod(0o755)
                result = subprocess.run(
                    ["bash", str(root / "tools/ci.sh"), *arguments], capture_output=True, text=True,
                    env={"PATH": f"{root}/bin:/usr/bin:/bin", "HOME": temp})
                self.assertEqual(result.returncode, 0, result.stderr)
                return (root / "log").read_text().splitlines()

        full, presets = run(), ("host-debug", "host-release", "host-tsan")
        common = [line for line in full if not any(preset in line for preset in presets)]
        self.assertGreaterEqual(len(common), 15)
        for preset in presets:
            own = [line for line in full if preset in line]
            for stage in ("--fresh --preset", "source.py compile", "bin/cppcheck", "--build --preset", "host_tests.py"):
                self.assertEqual(sum(stage in line for line in own), 1, (preset, stage))
            expected = [re.sub(r" full$", f" {preset}", line)
                        for line in full if line in common or line in own]
            self.assertEqual(run("--preset", preset), expected)


if __name__ == "__main__":
    unittest.main()
