"""Build one T25S profile twice from nothing and check the image. Never talks to a device.

Run it inside an ESP-IDF v6.0.2 environment: tools/build/t25s.py diagnostic|release [SERVER_FILE]
Without the private server file, see server.py, the image cannot connect. The manifest says which.
"""

import hashlib
import json
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/gates"))

import board  # noqa: E402
import server  # noqa: E402
from inventory import inventory  # noqa: E402
from map_budget import allocated_elf, union_size  # noqa: E402
from source import TUS, WARNING_FLAGS  # noqa: E402
from toolchain import vendor_files  # noqa: E402

BOARD = "t25s"
PROFILES = ("diagnostic", "release")
SDK = "7101770dc6db2667b3c477cc31365dd1acd6db4e"  # ESP-IDF v6.0.2
# The TLS port of the host is written for both. FW-055 builds it with the sockets and the TLS of the SDK.
SHARED = {f"host/platform/{name}.cpp" for name in ("tcp_socket", "tls_network", "tls_stream")}
APP_LIMIT = 3_670_016  # 3.5 MiB
SLOTS = [(0x20000, 0x400000), (0x420000, 0x400000)]
OPUS = "/libopus_subset.a"
# Compiled like every portable source, but nothing in the image uses them. The first serves the gates
# of the host, the second waits for camera and BLE. The console is in the diagnostic profile only.
IDLE = {"components/gate_smoke/gate_smoke.cpp", "components/resources/lease_owner.cpp"}
# Updates are not wired in yet, see docs/UPDATE.md.
IDLE |= {f"components/update/download/{name}.cpp" for name in ("http_get", "image", "updater")}
IDLE |= {f"components/update/health/{name}.cpp" for name in ("boot", "hand_back", "journal", "trial")}
IDLE |= {"components/wire/manifest.cpp"}
CONSOLE = {f"components/diagnostics/{name}.cpp" for name in ("command", "journal", "report")}
UNUSED = {"diagnostic": IDLE, "release": IDLE | CONSOLE}
# The S3 maps its internal SRAM on two buses: 0x40378000 and 0x3fc88000 are the same byte.
IRAM, DRAM, ALIAS = (0x40370000, 0x403E0000), (0x3FC88000, 0x3FD00000), 0x6F0000
EXTERNAL = ((0x3C000000, 0x3E000000), (0x42000000, 0x44000000))
HEX = "(0x[0-9a-f]+)"
SECTION = re.compile(rf"^(\.\S+)\s+{HEX}\s+{HEX}", re.MULTILINE)
INPUT = re.compile(rf"^ \S+\s+{HEX}\s+{HEX} (\S+\.a)\((\S+)\)$", re.MULTILINE)


def within(address, *ranges):
    return any(start <= address < end for start, end in ranges)


def body(map_text):
    _, marker, text = map_text.partition("Linker script and memory map")
    if not marker:
        raise ValueError("incomplete linker map")
    return text


def sram(sections):
    return {(name, start, size) for name, start, size in sections if size and within(start, IRAM, DRAM)}


def static_memory(map_text, elf_sections):
    """Static internal RAM by bus, from the linker map, cross-checked with the ELF."""
    sections = sram((name, int(start, 16), int(size, 16))
                    for name, start, size in SECTION.findall(body(map_text)))
    if sections != sram(elf_sections):
        raise ValueError("internal RAM sections of the map and the ELF differ")
    spans = {"iram": [], "dram": []}
    for name, start, size in sections:
        if name == ".dram0.dummy":  # Skips the addresses that IRAM already uses.
            continue
        bus, start = ("iram", start) if within(start, IRAM) else ("dram", start + ALIAS)
        spans[bus].append((start, start + size))
    usage = {bus: union_size(used) for bus, used in spans.items()}
    usage["internal"] = union_size(spans["iram"] + spans["dram"])
    if not usage["iram"] or not usage["dram"] or usage["internal"] != usage["iram"] + usage["dram"]:
        raise ValueError("IRAM and DRAM sections are missing or overlap")
    return usage


def linked_objects(map_text):
    """Bytes that each archive member has in the image or in internal RAM."""
    members = defaultdict(int)
    for start, size, archive, member in INPUT.findall(body(map_text)):
        if within(int(start, 16), IRAM, DRAM, *EXTERNAL):
            members[archive, member] += int(size, 16)
    return members


def relaxed(flags):
    """Whether a warning is off or no error after the last flag that names it."""
    last = {}
    for flag in flags:
        if match := re.fullmatch("-W(no-)?(?:error=)?(.+)", flag):
            last[match[2]] = match[1]
    return "-w" in flags or any(last.values())


def include_directories(flags):
    """Of -I and -isystem, joined to their path or not."""
    for flag, following in zip(flags, [*flags[1:], ""]):
        if match := re.match("-I|-isystem", flag):
            yield Path(flag[match.end():] or following)


def compiled_sources(entries, expected):
    """Map each authored source to its archive member, after checking the list and the warnings."""
    found = {}
    for entry in entries:
        path = Path(entry["file"]).resolve()
        if not path.is_relative_to(ROOT) or path.is_relative_to(ROOT / "build"):
            continue
        path = str(path.relative_to(ROOT))
        if path in found:
            raise ValueError(f"{path}: compiled twice")
        out = Path(entry["output"])  # Relative or absolute, depending on the version of CMake.
        out = str(out.relative_to(entry["directory"]) if out.is_absolute() else out)
        folder, _, rest = out.partition("/CMakeFiles/")
        target, _, member = rest.partition(".dir/")
        name = target.removeprefix("__idf_")
        found[path] = (f"{folder}/lib{name}.a", Path(member).name)
        flags = shlex.split(entry["command"])
        if not WARNING_FLAGS <= set(flags) or relaxed(flags):
            raise ValueError(f"{path}: warnings are missing or relaxed")
        if path.startswith("components/") and any(
            not directory.is_relative_to(ROOT) for directory in include_directories(flags)
        ):
            raise ValueError(f"{path}: portable code sees a platform include directory")
    if found.keys() != expected:
        raise ValueError(f"target sources differ from the list: {sorted(found.keys() ^ expected)}")
    return found


def expected_sources():
    listed = set((ROOT / "components/portable_sources.txt").read_text().splitlines())
    platform = {str(source.path) for source in inventory(vendor=vendor_files())
                if source.category == "platform" and source.path.suffix in TUS}
    return listed | platform | SHARED


def linked_sources(sources, objects, unused=frozenset()):
    """Bytes of each authored source. Exactly those in `unused` have to be missing."""
    usage = {path: objects.get(member, 0) for path, member in sorted(sources.items())}
    dropped = {path for path, size in usage.items() if not size}
    if missing := sorted(dropped - unused):
        raise ValueError(f"not in the image: {missing}")
    if used := sorted(unused - dropped):
        raise ValueError(f"in the image, but listed as unused: {used}")
    if not any(archive.endswith(OPUS) for archive, _ in objects):
        raise ValueError("not in the image: libopus")
    return usage


def partitions(table):
    rows = []
    for magic, kind, subtype, offset, size, label, _ in struct.iter_unpack("<HBBII16sI", table):
        if magic != 0x50AA:
            break
        rows.append({"name": label.rstrip(b"\0").decode(), "type": kind, "subtype": subtype,
                     "offset": offset, "size": size})
    slots = [(row["subtype"], row["offset"], row["size"]) for row in rows if row["type"] == 0]
    if slots != [(0x10 + index, *slot) for index, slot in enumerate(SLOTS)]:  # ota_0, ota_1
        raise ValueError("app slots differ from the installed layout")
    return rows


def check_size(size):
    if size > min(APP_LIMIT, *(length for _, length in SLOTS)):
        raise ValueError(f"app has {size} B, more than its {APP_LIMIT} B limit or its slot")


def check_config(defaults, sdkconfig):
    """Kconfig drops an unknown or impossible option without an error."""
    wanted = {line for line in defaults.splitlines() if re.match("(# )?CONFIG_", line)}
    if missing := wanted - set(sdkconfig.splitlines()):
        raise ValueError(f"options without effect: {sorted(missing)}")


def output(*command):
    return subprocess.check_output(command, text=True).strip()


def build(profile, tree):
    facts = board.load(BOARD)
    board.check_partitions(facts, (ROOT / "profiles/base/partitions.csv").read_text())
    generated = tree.parent / "board.defaults"
    generated.parent.mkdir(parents=True, exist_ok=True)
    generated.write_text(board.sdk_defaults(facts))
    # The board comes last. If a profile contradicts it, check_config finds the lost line.
    defaults = [*(f"profiles/base/{name}.defaults" for name in ("common", profile)), str(generated)]
    shutil.rmtree(tree, ignore_errors=True)
    # Without ccache, or the second build would only copy the objects of the first.
    subprocess.run(["idf.py", "--no-ccache", "-B", tree, f"-DSDKCONFIG={tree}/sdkconfig",
                    f"-DMIKROBI_BOARD={BOARD}", f"-DMIKROBI_SERVER_INCLUDE={tree.parent}/server",
                    f"-DSDKCONFIG_DEFAULTS={';'.join(defaults)}", "build"], cwd=ROOT, check=True)
    check_config("\n".join((ROOT / path).read_text() for path in defaults),
                 (tree / "sdkconfig").read_text())


def inspect(profile, tree):
    app = (tree / "mikrobi_firmware.bin").read_bytes()
    check_size(len(app))
    table = (tree / "partition_table/partition-table.bin").read_bytes()
    entries = json.loads((tree / "compile_commands.json").read_text())
    sources = compiled_sources(entries, expected_sources())
    compiler = next(shlex.split(entry["command"])[0] for entry in entries
                    if entry["file"].endswith("app_main.cpp"))
    map_text = (tree / "mikrobi_firmware.map").read_text()
    objects = linked_objects(map_text)
    archives = defaultdict(int)
    for (archive, _), size in objects.items():
        archives[Path(archive).name if Path(archive).is_absolute() else archive] += size
    sections = allocated_elf(output(compiler.removesuffix("g++") + "readelf", "-W", "-S",
                                    str(tree / "mikrobi_firmware.elf")))
    return {
        "compiler": output(compiler, "--version").splitlines()[0],
        "version": app[0x30:0x50].rstrip(b"\0").decode("ascii"),
        "app": {"bytes": len(app), "sha256": hashlib.sha256(app).hexdigest()},
        "layout": {"sha256": hashlib.sha256(table).hexdigest(), "partitions": partitions(table)},
        "static_ram_bytes": static_memory(map_text, sections),
        "linked_source_bytes": linked_sources(sources, objects, UNUSED[profile]),
        "linked_archive_bytes": dict(sorted(archives.items())),
    }


def main(profile, server_file=None):
    revision = output("git", "-C", os.environ["IDF_PATH"], "rev-parse", "HEAD")
    if revision != SDK:
        raise ValueError(f"ESP-IDF is at {revision}, expected {SDK}")
    base = ROOT / "build" / f"t25s-{profile}"
    server.write(base / "server", server_file)
    # Names of different length, so that an embedded build path cannot go unnoticed.
    results = []
    for name in ("first", "second-tree"):
        build(profile, base / name)
        results.append(inspect(profile, base / name))
    if results[0] != results[1]:
        changed = [key for key in results[0] if results[0][key] != results[1][key]]
        raise ValueError(f"two clean builds differ in {changed}")
    manifest = {"profile": profile, "source": output("git", "-C", str(ROOT), "rev-parse", "HEAD"),
                "sdk": revision, "server": server_file is not None, **results[0]}
    text = json.dumps(manifest, indent=2) + "\n"
    (base / "manifest.json").write_text(text)
    print(text, end="")


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3) or sys.argv[1] not in PROFILES:
        sys.exit(__doc__)
    try:
        main(*sys.argv[1:])
    except (OSError, KeyError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"T25S build: {error}")
