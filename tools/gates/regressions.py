"""Run the registered gate regression suites and require actual test results."""

import json
import sys
import unittest

from inventory import ROOT

sys.path.insert(0, str(ROOT / "tests/quality"))
required = json.loads((ROOT / "docs/quality/host-tests.json").read_text())["python"]
suite = unittest.defaultTestLoader.loadTestsFromNames(required["suites"])
if suite.countTestCases() < required["minimum"]:
    sys.exit("Missing quality gate regression tests")
result = unittest.TextTestRunner(verbosity=2).run(suite)
if not result.wasSuccessful() or result.skipped or result.expectedFailures:
    sys.exit(1)
