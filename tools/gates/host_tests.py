"""Audit host test inventory, final link instrumentation and CTest results."""

import json
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

from inventory import ROOT
from source import SANITIZERS, TOOL_BIN


def verify_inventory(tests, required, build, prefixes=None):
    names = {test["name"] for test in tests}
    if not required or not required <= names or len(names) != len(tests):
        raise ValueError(f"missing or duplicate host tests: {sorted(required - names)}")
    executables = set()
    for test in tests:
        props = {p["name"]: p["value"] for p in test["properties"]}
        if any(key in props for key in (
            "DISABLED", "SKIP_RETURN_CODE", "SKIP_REGULAR_EXPRESSION", "WILL_FAIL",
            "PASS_REGULAR_EXPRESSION", "ENVIRONMENT", "ENVIRONMENT_MODIFICATION",
        )):
            raise ValueError(f"{test['name']}: disabling or overriding CTest properties")
        command = test.get("command", [])
        binary = Path(command[0]).resolve() if command else build
        if not binary.is_relative_to(build) or not binary.is_file():
            raise ValueError(f"{test['name']}: expected a built CTest executable")
        if not props.get("TIMEOUT", 0) > 0:
            raise ValueError(f"{test['name']}: missing CTest timeout")
        selectors = [arg for arg in command[1:] if arg.startswith("--test-case=")]
        prefix = (prefixes or {}).get(binary.relative_to(build).as_posix(), "")
        case = test["name"].removeprefix(prefix)
        if selectors and (not case or not test["name"].startswith(prefix)
                          or selectors != ["--test-case=" + case.replace(",", r"\,")]):
            raise ValueError(f"{test['name']}: test executable does not select the discovered case")
        executables.add(binary)
    return names, executables


def check_runtime(executable, preset):
    symbols = subprocess.check_output(["nm", executable], text=True)
    runtime = {"__asan_init": "host-debug", "__ubsan_handle_": "host-debug", "__tsan_init": "host-tsan"}
    expected = {symbol for symbol, profile in runtime.items() if profile == preset}
    if preset == "host-tsan" and sys.platform == "linux":
        expected.add("__ubsan_handle_")  # Ubuntu's static TSan runtime bundles these handlers.
    present = {symbol for symbol in runtime if symbol in symbols}
    if present != expected:
        raise ValueError(f"{executable.name}: incorrect {preset} sanitizer runtime linkage")


def verify_results(report, names):
    root = ET.parse(report).getroot()
    results = root.findall(".//testcase")
    passed = {x.attrib["name"] for x in results if x.get("status", "run") == "run"
              and all(x.find(tag) is None for tag in ("failure", "error", "skipped"))}
    if passed != names or len(results) != len(names):
        raise ValueError("CTest execution differs from required inventory")
    return len(passed)


def main(preset):
    build = (ROOT / "build" / preset).resolve()
    policy = json.loads((ROOT / "docs/quality/host-tests.json").read_text())
    required = set(policy["all"] + policy[preset])
    ctest = [TOOL_BIN / "ctest", "--test-dir", build]
    shown = json.loads(subprocess.check_output([*ctest, "--show-only=json-v1"], text=True))
    names, executables = verify_inventory(shown["tests"], required, build, policy.get("doctest_prefixes"))
    rules = subprocess.check_output([TOOL_BIN / "ninja", "-C", build, "-t", "targets", "all"], text=True)
    linked = {(build / line.rsplit(": ", 1)[0]).resolve() for line in rules.splitlines()
              if ": C_EXECUTABLE_LINKER__" in line or ": CXX_EXECUTABLE_LINKER__" in line}
    if not executables <= linked:
        raise ValueError("CTest command is not a linked host target")
    for binary in sorted(executables):
        check_runtime(binary, preset)
    with tempfile.TemporaryDirectory(prefix="ctest-", dir=build) as temp:
        results = Path(temp) / "tests.xml"
        subprocess.run(
            [*ctest, "--no-tests=error", "--output-on-failure", "--output-junit", results],
            check=True,
        )
        passed = verify_results(results, names)
    evidence = ROOT / "build/gate-evidence" / f"{preset}.json"
    commands = json.loads((build / "compile_commands.json").read_text())
    evidence.write_text(json.dumps({
        "configuration": preset, "sanitizers": SANITIZERS[preset],
        "analyzed_tus": len(commands), "discovered": len(names), "passed": passed,
    }, indent=2) + "\n")


if __name__ == "__main__":
    try:
        main(sys.argv[1])
    except (OSError, KeyError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"Host tests: {error}")
