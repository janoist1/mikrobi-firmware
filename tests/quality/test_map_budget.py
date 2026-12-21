"""Synthetic gate tests. FW-066 qualifies the real ESP-IDF profiles."""

import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/gates"))
from map_budget import account, allocated_elf, validate_profile, violations

FIXTURES = Path(__file__).with_name("fixtures")
MAP = (FIXTURES / "smoke.ldmap").read_text(encoding="utf-8")
PROFILE = json.loads((FIXTURES / "smoke-map-profile.json").read_text(encoding="utf-8"))


class MapBudgetTest(unittest.TestCase):
    def test_counts_bss_noinit_and_aliases(self):
        usage = account(MAP, PROFILE)
        self.assertEqual(usage, {"internal": 48, "dram": 32, "iram": 32, "flash": 24, "psram": 8})
        self.assertEqual(violations(usage, validate_profile(PROFILE, MAP.encode())), [])

    def test_rejects_each_ceiling_breach(self):
        usage = account(MAP, PROFILE)
        for kind, limit in validate_profile(PROFILE, MAP.encode()).items():
            with self.subTest(kind=kind):
                ceilings = {**validate_profile(PROFILE, MAP.encode()), kind: limit - 1}
                self.assertEqual(violations(usage, ceilings), [f"{kind}: {limit} B exceeds {limit - 1} B ceiling"])

    def test_rejects_missing_and_unknown_accounting(self):
        cases = [
            (MAP.replace(".dram0.noinit", ".unlisted"), "missing section accounting"),
            (MAP.replace("0x00004000         0x00000008", "0x00005000         0x00000008"), "unknown"),
            (MAP.replace("0x00004000         0x00000008", "0x000041ff         0x00000008"), "exceeds"),
            (MAP.replace("Linker script and memory map", ""), "missing GNU map"),
        ]
        for map_text, diagnostic in cases:
            with self.subTest(diagnostic=diagnostic):
                with self.assertRaisesRegex(ValueError, diagnostic):
                    account(map_text, PROFILE)

    def test_reserved_names_truncation_and_unused_regions(self):
        discarded = MAP.replace("OUTPUT(", "/DISCARD/\n *(.discarded)\nOUTPUT(")
        self.assertEqual(account(discarded, PROFILE), account(MAP, PROFILE))
        with self.assertRaisesRegex(ValueError, "unknown output section record"):
            account(MAP.replace("OUTPUT(", "/DISCARD/ 0x1000 0x80\nOUTPUT("), PROFILE)
        mutated = MAP.replace("OUTPUT(", "reserved_ram 0x00001080 0x80\nOUTPUT(")
        usage = account(mutated, PROFILE)
        self.assertEqual(usage["dram"], 160)
        self.assertTrue(violations(usage, validate_profile(PROFILE, MAP.encode())))
        with self.assertRaisesRegex(ValueError, "missing GNU output marker"):
            account(MAP.split(".flash.text")[0], PROFILE)
        with self.assertRaisesRegex(ValueError, "unknown or duplicate memory region"):
            account(MAP.replace("*default*", "unused_seg"), PROFILE)
        with self.assertRaisesRegex(ValueError, "unknown output section record"):
            account(MAP.replace("OUTPUT(", "@reserved 0x00001080 0x80\nOUTPUT("), PROFILE)

    def test_ceiling_requires_frozen_usage_and_capacity(self):
        invalid = {**PROFILE, "budgets": {
            **PROFILE["budgets"], "dram": {**PROFILE["budgets"]["dram"], "ceiling": 9999},
        }}
        with self.assertRaisesRegex(ValueError, "invalid ceiling"):
            validate_profile(invalid, MAP.encode())
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            validate_profile(PROFILE, MAP.encode() + b"\n")

    def test_elf_allocated_inventory_must_match(self):
        sections = allocated_elf(
            "  [ 1] reserved_ram NOBITS 00001080 000100 000080 00 WA 0 0 8\n"
            "  [ 2] .debug_info PROGBITS 00000000 000100 000080 00 0 0 8\n"
        )
        self.assertEqual(sections, {("reserved_ram", 0x1080, 0x80)})
        with self.assertRaisesRegex(ValueError, "map and ELF allocated section inventories differ"):
            account(MAP, PROFILE, sections)
