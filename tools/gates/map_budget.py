"""Account for GNU linker-map VMAs using a profile's explicit physical aliases."""

import argparse
import hashlib
import json
import re
import subprocess
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path

MAPPED_KINDS = {"dram", "iram", "flash", "psram"}
CEILING_KEYS = {"internal", "dram", "iram"}
HEX = r"0x[0-9a-fA-F]+"
MEMORY = re.compile(rf"^(\S+)\s+({HEX})\s+({HEX})(?:\s+\S+)?$")
SECTION = re.compile(r"^([.\w$][\w.$-]*)(.*)$")
SPAN = re.compile(rf"^\s+({HEX})\s+({HEX})(?:\s+load address {HEX})?\s*$")
METADATA = re.compile(
    r"\.(?:(?:z?debug|stab|xtensa|xt)(?:[_.].*)?|comment|(?:gnu|riscv)[.]attributes)\Z"
)
COMMAND = re.compile(r"^(?:(?:LOAD|START GROUP|END GROUP|As-needed library included)\b|\s*\Z)")
OUTPUT = re.compile(r"^OUTPUT\(.+\)\s*$")


@dataclass(frozen=True)
class Region:
    kind: str
    origin: int
    length: int
    physical: int


def read_regions(memory: str, aliases: dict) -> list[Region]:
    regions = []
    configured = set()
    default = False
    for line in memory.splitlines():
        content = line.strip()
        if not content or content.split() == ["Name", "Origin", "Length", "Attributes"]:
            continue
        match = MEMORY.fullmatch(content)
        if not match:
            raise ValueError("unrecognized memory region record")
        name, origin, length = match.groups()
        if name == "*default*" and not default:
            default = True
            continue
        if name in configured or name not in aliases:
            raise ValueError(f"unknown or duplicate memory region {name}")
        kind, physical = aliases[name]
        if kind not in MAPPED_KINDS or type(physical) is not int or physical < 0:
            raise ValueError(f"invalid region configuration for {name}")
        if int(length, 16) <= 0:
            raise ValueError(f"empty memory region {name}")
        configured.add(name)
        regions.append(Region(kind, int(origin, 16), int(length, 16), physical))
    if configured != aliases.keys() or not {"dram", "iram"} <= {r.kind for r in regions}:
        raise ValueError("missing configured memory regions")
    return regions


def read_sections(body: str):
    lines = iter(body.partition("Cross Reference Table")[0].splitlines())
    complete = False
    seen = set()
    for line in lines:
        if OUTPUT.fullmatch(line):
            if complete:
                raise ValueError("duplicate GNU map output marker")
            complete = True
            continue
        if not line or line[0].isspace():
            continue  # GNU ld indents input sections and linker-script expressions.
        if re.fullmatch(rf"/DISCARD/\s*(?:{HEX}\s+0x0+\s*)?", line):
            continue
        if COMMAND.match(line) and not re.search(rf"\s+{HEX}\s+{HEX}", line):
            continue
        match = SECTION.fullmatch(line)
        if not match:
            raise ValueError("unknown output section record")
        name, fields = match.groups()
        location = SPAN.fullmatch(fields if fields.strip() else next(lines, ""))
        if location is None:
            raise ValueError(f"missing address or size for output section {name}")
        start, size = (int(value, 16) for value in location.groups())
        if size and (start or not METADATA.fullmatch(name)):
            if name in seen:
                raise ValueError(f"duplicate allocated output section {name}")
            seen.add(name)
            yield name, start, size
    if not complete:
        raise ValueError("incomplete map: missing GNU output marker")


def union_size(spans: list[tuple[int, int]]) -> int:
    total = end = 0
    for start, stop in sorted(spans):
        total += max(0, stop - max(start, end))
        end = max(end, stop)
    return total


def usage_by_kind(spans):
    usage = {kind: union_size(spans[kind]) for kind in sorted(MAPPED_KINDS)}
    usage["internal"] = union_size(spans["dram"] + spans["iram"])
    return usage


def account(map_text: str, profile: dict, elf_sections=None) -> dict[str, int]:
    _, memory_heading, rest = map_text.partition("Memory Configuration")
    memory, section_heading, body = rest.partition("Linker script and memory map")
    if not memory_heading or not section_heading:
        raise ValueError("missing GNU map memory or section table")
    regions = read_regions(memory, profile["regions"])
    sections = set(read_sections(body))
    if elf_sections is not None and sections != elf_sections:
        raise ValueError("map and ELF allocated section inventories differ")
    spans = defaultdict(list)
    for name, start, size in sections:
        matches = [r for r in regions if r.origin <= start < r.origin + r.length]
        if len(matches) != 1:
            raise ValueError(f"{name} has an unknown or ambiguous memory region")
        region = matches[0]
        if start + size > region.origin + region.length:
            raise ValueError(f"{name} exceeds its memory region")
        physical_start = region.physical + start - region.origin
        spans[region.kind].append((physical_start, physical_start + size))
    missing = set(profile["required_sections"]) - {section[0] for section in sections}
    available = {r.kind for r in regions}
    if missing or any(not spans[kind] for kind in available):
        raise ValueError(f"missing section accounting: {', '.join(sorted(missing)) or 'region usage'}")
    return usage_by_kind(spans)


def validate_profile(profile: dict, baseline: bytes):
    reference = profile["baseline"]
    if not reference["revision"] or hashlib.sha256(baseline).hexdigest() != reference["sha256"]:
        raise ValueError("frozen baseline map revision or digest mismatch")
    _, _, remainder = baseline.decode().partition("Memory Configuration")
    memory = remainder.partition("Linker script and memory map")[0]
    regions = read_regions(memory, profile["regions"])
    spans = defaultdict(list)
    for region in regions:
        spans[region.kind].append((region.physical, region.physical + region.length))
    layout = usage_by_kind(spans)
    actual = account(baseline.decode(), profile)
    budgets = profile["budgets"]
    if budgets.keys() != CEILING_KEYS:
        raise ValueError("provide internal, DRAM and IRAM budgets")
    limits = {}
    for kind, budget in budgets.items():
        frozen, capacity, ceiling = (budget[k] for k in ("frozen_usage", "capacity", "ceiling"))
        if (
            budget.keys() != {"frozen_usage", "capacity", "ceiling"}
            or any(type(value) is not int for value in budget.values())
            or frozen != actual[kind]
            or not 0 <= ceiling <= min(frozen, capacity)
            or not 0 < capacity <= layout[kind]
        ):
            raise ValueError(f"{kind}: invalid ceiling, frozen usage or usable capacity")
        limits[kind] = ceiling
    return limits


def allocated_elf(text):
    sections = set()
    for line in text.splitlines():
        match = re.match(r"^\s*\[\s*(\d+)\]\s+(.*)$", line)
        if not match or match[1] == "0":
            continue
        fields = match[2].split()
        if len(fields) not in {9, 10}:
            raise ValueError("unknown ELF section record")
        if len(fields) == 10 and "A" in fields[6]:
            name, _, address, _, size, *_ = fields
            if int(size, 16):
                sections.add((name, int(address, 16), int(size, 16)))
    if not sections:
        raise ValueError("ELF has no allocated sections")
    return sections


def violations(usage: dict[str, int], ceilings: dict[str, int]) -> list[str]:
    return [
        f"{kind}: {usage[kind]} B exceeds {limit} B ceiling"
        for kind, limit in sorted(ceilings.items()) if usage[kind] > limit
    ]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("map", type=Path)
    parser.add_argument("profile", type=Path)
    parser.add_argument("--elf", type=Path)
    parser.add_argument("--readelf", default="readelf")
    parser.add_argument("--evidence", type=Path)
    args = parser.parse_args()
    try:
        profile = json.loads(args.profile.read_text(encoding="utf-8"))
        reference = args.profile.parent / profile["baseline"]["map"]
        ceilings = validate_profile(profile, reference.read_bytes())
        sections = None
        if args.elf:
            sections = allocated_elf(subprocess.check_output(
                [args.readelf, "-W", "-S", args.elf], text=True,
            ))
        elif profile.get("synthetic") is not True:
            raise ValueError("allocated ELF sections are required for an actual target profile")
        usage = account(args.map.read_text(encoding="utf-8"), profile, sections)
        failures = violations(usage, ceilings)
        if args.evidence:
            args.evidence.write_text(json.dumps({
                "bytes": usage, "fixture_sha256": hashlib.sha256(args.map.read_bytes()).hexdigest(),
                "passed": not failures,
            }, indent=2) + "\n")
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        parser.exit(1, f"Map budget: {error}\n")
    print("Map bytes: " + ", ".join(f"{kind}={size}" for kind, size in usage.items()), flush=True)
    if failures:
        parser.exit(1, "\n".join(failures) + "\n")


if __name__ == "__main__":
    main()
