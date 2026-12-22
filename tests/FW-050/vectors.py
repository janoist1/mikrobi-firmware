"""Reduce PR-016 release fixtures to whitespace-delimited test data for doctest."""

from hashlib import sha256
import json
from pathlib import Path
import sys


def project(case, output):
    # The model accepts local check results. Compute them from inputs independently
    # of the expected phase. Only a confirmed digest can short-circuit an offer.
    installed = None
    for step in case["steps"]:
        action = step["action"]
        if action == "offer":
            manifest = step["manifest"]
            if manifest["pack"] != "pack1":
                action = "incompatible"
            elif manifest["sha256"] == installed:
                action = "installed"
        elif action == "finish":
            data = step["image"].encode()
            valid = len(data) == manifest["size"] and sha256(data).hexdigest() == manifest["sha256"]
            action = "verified" if valid else "bad"
        elif action == "timeout" and "elapsed_ms" not in step:
            action = "bad"
        if step.get("outcome") == "confirmed" and step["last"] == manifest["selection"]:
            installed = manifest["sha256"]
        print(case["id"], action, manifest["selection"], step.get("elapsed_ms", 0),
              step["expect"], step["running"], step["selected"], step.get("last", -2),
              step.get("attempts", -1), step.get("outcome", "-"), file=output)


if __name__ == "__main__":
    with Path(sys.argv[2]).open("w", encoding="ascii") as output:
        for case in json.loads(Path(sys.argv[1]).read_bytes())["cases"]:
            project(case, output)
