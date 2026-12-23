"""Verify bootstrapped host tools and manifest-backed build inputs."""

import hashlib
import json
import re
import subprocess
import sys
import tomllib
from pathlib import Path

from inventory import ROOT, git_paths

POLICY = ROOT / "docs/quality/host.toml"
TASK_ID = re.compile(r"FW-[0-9]{3}")
SDL_BLOCK = '''option(MIKROBI_HOST_SDL "Enable SDL host drivers" OFF)
if(MIKROBI_HOST_SDL)
    find_package(SDL3 3.4.22 EXACT CONFIG REQUIRED)
endif()'''
# FW-070 generates the board constants with a script of this repository.
BOARD_COMMAND = '''    execute_process(COMMAND "${python}" -I "${repo}/tools/build/board.py" "${output}" "${selected}"
        ${ARGN} RESULT_VARIABLE status)'''
SDL_HEADERS = {Path("third_party/sdl3/include/SDL3") / name for name in ("SDL.h", "SDL_audio.h")}


def host_policy():
    return tomllib.loads(POLICY.read_text())


def vendor_bytes(root, name):
    """Read a regular file inside third_party without following links out of its place."""
    path = Path(name)
    if path.parts[:1] != ("third_party",) or path.is_absolute() or ".." in path.parts:
        raise ValueError(f"{name}: invalid vendor path")
    if (root / path).resolve() != root.resolve() / path or not (root / path).is_file():
        raise ValueError(f"{name}: vendor input is no regular file")
    return (root / path).read_bytes()


def vendor_digests(root, entry):
    """Return reviewed path digests, including those in an optional digest-pinned list."""
    digests = list(entry["files"].items())
    if "digest_list" in entry:
        listing = Path(entry["digest_list"])
        if str(listing) not in entry["files"]:
            raise ValueError(f"{listing}: unpinned or modified vendor digest list")
        content = vendor_bytes(root, listing)
        if hashlib.sha256(content).hexdigest() != entry["files"][str(listing)]:
            raise ValueError(f"{listing}: unpinned or modified vendor digest list")
        for line in content.decode().splitlines():
            record = re.fullmatch(r"([0-9a-f]{64})  ([\w./+-]+)", line)
            if not record:
                raise ValueError(f"{listing}: malformed vendor digest record")
            digests.append((str(listing.parent / record[2]), record[1]))
    return digests


def vendor_files(root=ROOT, policy=None):
    if policy is None:
        policy = host_policy()
    files = set()
    for entry in policy["vendor"].values():
        if not (TASK_ID.fullmatch(entry["task"]) and entry["notice"] in entry["files"]
                and entry["license"] and entry["url"].startswith("https://")):
            raise ValueError("invalid vendor approval")
        for name, digest in vendor_digests(root, entry):
            path = Path(name)
            if hashlib.sha256(vendor_bytes(root, name)).hexdigest() != digest or path in files:
                raise ValueError(f"{name}: vendor digest mismatch or duplicate")
            files.add(path)
    return files


def version(command):
    return subprocess.check_output(command, text=True, stderr=subprocess.PIPE).splitlines()[0]


def verify_platform(profile, compiler, sdk):
    apple = re.match(r"Apple clang version [0-9]+\.[0-9]+(?=\.|\s|$)", compiler)
    family = apple[0] if apple else compiler.partition(" (")[0]
    exception = profile.get("exception", {})
    reviewed = exception.get("compiler") == compiler and exception.get("sdk") == sdk
    if reviewed and TASK_ID.fullmatch(exception.get("task", "")) and all(
        exception.get(field, "").strip() for field in ("reviewer", "rationale")
    ):
        return
    if family not in profile["compiler"]:
        raise ValueError("unapproved Clang identity or version")
    if profile["sdk"] and sdk not in profile["sdk"]:
        raise ValueError("unapproved macOS SDK version")


def audit_build_inputs(root, paths, vendor):
    # Configure performs no package acquisition. New mechanisms need an explicit gate.
    for path in paths:
        if path in vendor:
            continue
        if path.name.startswith("idf_component") or path.is_relative_to("managed_components"):
            raise ValueError(f"{path}: register IDF dependency reconciliation before use")
        if path.suffix == ".cmake" or path.name == "CMakeLists.txt":
            # Keep lines that could end a quoted or bracket argument begun earlier.
            content = re.sub(r"""(?m)^[ \t]*#[^"\\\]\n]*$""", "", (root / path).read_text())
            # FW-059 and FW-060 share one optional package in their parent directory.
            if (path == Path("host/CMakeLists.txt") and SDL_HEADERS <= vendor
                    and host_policy()["vendor"].get("sdl3", {}).get("version") == "3.4.22"):
                content = re.sub(r"(?m)^" + re.escape(SDL_BLOCK) + "$", "", content, count=1)
            if path == Path("host/cmake/board.cmake"):
                content = content.replace(BOARD_COMMAND, "", 1)
            if re.search(
                r'\b(?:(?:set|option)\s*\(\s*|list\s*\(\s*(?:APPEND|PREPEND|INSERT)\s+)'
                r'(?:"|\[=*\[)?(?:(?:ENV|CACHE)\{)?'
                r'(?:MIKROBI_HOST_SDL|SDL3_DIR|SDL3_ROOT|CMAKE_PREFIX_PATH)\b'
                r"|\b(?:FetchContent\w*|ExternalProject\w*|execute_process|cmake_language)\s*\("
                r"|\bfile\s*\(\s*(?:DOWNLOAD|UPLOAD)\b"
                r"|\bfind_(?:package|library|program|path|file)\s*\((?!\s*(?:Python3|Threads)\b)",
                content, flags=re.IGNORECASE,
            ):
                raise ValueError(f"{path}: undeclared CMake dependency acquisition")


def main():
    policy = host_policy()
    vendor = vendor_files(policy=policy)
    audit_build_inputs(ROOT, git_paths(), vendor)
    if "--cppcheck-source" in sys.argv:
        cppcheck = policy["tools"]["cppcheck"]
        if not re.fullmatch(r"[0-9a-f]{64}", cppcheck["sha256"]):
            raise ValueError("invalid cppcheck archive digest")
        print(cppcheck["url"], cppcheck["sha256"])
        return
    if "--fast" in sys.argv:
        return
    cppcheck = policy["tools"]["cppcheck"]
    if version(["cppcheck", "--version"]) != f"Cppcheck {cppcheck['version']}":
        raise ValueError(f"Expected Cppcheck {cppcheck['version']}")
    cc = "clang" if sys.platform == "darwin" else "clang-18"
    cxx = "clang++" if sys.platform == "darwin" else "clang++-18"
    sdk = version(["xcrun", "--show-sdk-version"]) if sys.platform == "darwin" else ""
    compilers = [version([name, "--version"]) for name in (cc, cxx)]
    if compilers[0] != compilers[1]:
        raise ValueError("C and C++ compiler versions differ")
    verify_platform(policy["profiles"][sys.platform], compilers[0], sdk)
    tool_bin = Path(sys.executable).absolute().parent
    facts = {
        "compiler": compilers[0], "sdk": sdk,
        "cmake": version([tool_bin / "cmake", "--version"]),
        "ninja": version([tool_bin / "ninja", "--version"]),
        "cppcheck": cppcheck["version"],
    }
    output = ROOT / "build/gate-evidence"
    output.mkdir(parents=True, exist_ok=True)
    (output / "toolchain.json").write_text(json.dumps(facts, indent=2) + "\n")
    print(f"Host toolchain: {facts['compiler']}, SDK {sdk or 'system'}, {facts['cmake']}, Ninja {facts['ninja']}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, KeyError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"Host tools: {error}")
