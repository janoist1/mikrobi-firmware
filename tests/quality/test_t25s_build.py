"""The checks of the T25S image catch each seeded failure without an SDK."""

import re
import struct
import sys
import unittest
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/build"))

import t25s  # noqa: E402

MAP = """Discarded input sections
 .text.unused   0x00000000       0x10 tools/build/components/hal/libhal.a(types.cpp.obj)
Linker script and memory map
.iram0.vectors  0x40378000      0x100
.iram0.text     0x40378100      0x300
.dram0.dummy    0x3fc88000      0x400
.dram0.data     0x3fc88400       0x20
.dram0.bss      0x3fc88420       0x60
.flash.text     0x42000020     0x1000
 .text.kept     0x42000020       0x20 tools/build/components/hal/libhal.a(types.cpp.obj)
 .text.a_name_too_long_for_its_column
                0x42000040       0x30 tools/build/components/hal/libhal.a(types.cpp.obj)
 .text.opus     0x42000080       0x40 tools/build/components/opus/libopus_subset.a(bands.c.obj)
 .text.dropped  0x00000000       0x50 tools/build/components/wire/libwire.a(json.cpp.obj)
"""
ELF = {(".iram0.vectors", 0x40378000, 0x100), (".iram0.text", 0x40378100, 0x300),
       (".dram0.dummy", 0x3FC88000, 0x400), (".dram0.data", 0x3FC88400, 0x20),
       (".dram0.bss", 0x3FC88420, 0x60), (".flash.text", 0x42000020, 0x1000)}
FLAGS = "-Wall -Wextra -Werror -Wshadow -Wconversion -Werror=trigraphs"


def entry(path, flags=FLAGS):
    folder, name = path.rsplit("/", 1)
    return {"file": str(ROOT / path), "command": f"g++ {flags} -c {path}",
            "output": f"tools/build/{folder}/CMakeFiles/{folder.split('/')[-1]}.dir/{name}.obj"}


def table(rows):
    return b"".join(struct.pack("<HBBII16sI", 0x50AA, *row, 0) for row in rows) + b"\xff" * 32


class T25sBuildTest(unittest.TestCase):
    def test_static_memory_counts_each_byte_once(self):
        self.assertEqual(t25s.static_memory(MAP, ELF), {"iram": 0x400, "dram": 0x80, "internal": 0x480})
        with self.assertRaisesRegex(ValueError, "map and the ELF differ"):
            t25s.static_memory(MAP, ELF - {(".dram0.bss", 0x3FC88420, 0x60)})
        overlap = MAP.replace("0x3fc88400 ", "0x3fc88300 ")
        with self.assertRaisesRegex(ValueError, "missing or overlap"):
            t25s.static_memory(overlap, ELF - {(".dram0.data", 0x3FC88400, 0x20)}
                               | {(".dram0.data", 0x3FC88300, 0x20)})
        with self.assertRaisesRegex(ValueError, "incomplete linker map"):
            t25s.static_memory("", ELF)

    def test_divergent_source_list_and_relaxed_warnings_fail(self):
        entries = [entry("components/hal/types.cpp"), entry("components/wire/json.cpp")]
        listed = {"components/hal/types.cpp", "components/wire/json.cpp"}
        self.assertEqual(t25s.compiled_sources(entries, listed)["components/hal/types.cpp"],
                         ("tools/build/components/hal/libhal.a", "types.cpp.obj"))
        for wrong in (listed - {"components/wire/json.cpp"}, listed | {"components/wire/new.cpp"}):
            with self.assertRaisesRegex(ValueError, "target sources differ"):
                t25s.compiled_sources(entries, wrong)
        path = "components/hal/types.cpp"
        absolute = entry(path) | {"directory": "/build", "output": "/build/" + entry(path)["output"]}
        self.assertEqual(t25s.compiled_sources([absolute], {path})[path],
                         ("tools/build/components/hal/libhal.a", "types.cpp.obj"))
        t25s.compiled_sources([entry(path, FLAGS + " -Wno-error=extra -Werror=extra")], {path})
        for flags in (FLAGS.replace("-Wextra", ""), FLAGS + " -Wno-unused-parameter", FLAGS + " -w",
                      FLAGS + " -Werror=extra -Wno-extra", FLAGS + " -Wno-error"):
            with self.assertRaisesRegex(ValueError, "missing or relaxed"):
                t25s.compiled_sources([entry(path, flags)], {path})
        for option in ("-I", "-I ", "-isystem", "-isystem "):
            flags = f"{FLAGS} {option}/opt/esp/idf/components/freertos"
            with self.assertRaisesRegex(ValueError, "platform include"):
                t25s.compiled_sources([entry(path, flags)], {path})

    def test_source_dropped_by_the_linker_fails(self):
        objects = t25s.linked_objects(MAP)
        hal = {"components/hal/types.cpp": ("tools/build/components/hal/libhal.a", "types.cpp.obj")}
        self.assertEqual(t25s.linked_sources(hal, objects), {"components/hal/types.cpp": 0x50})
        wire = {"components/wire/json.cpp": ("tools/build/components/wire/libwire.a", "json.cpp.obj")}
        with self.assertRaisesRegex(ValueError, "not in the image: .*json.cpp"):
            t25s.linked_sources({**hal, **wire}, objects)
        self.assertEqual(t25s.linked_sources({**hal, **wire}, objects, set(wire)),
                         {"components/hal/types.cpp": 0x50, "components/wire/json.cpp": 0})
        with self.assertRaisesRegex(ValueError, "listed as unused: .*types.cpp"):
            t25s.linked_sources({**hal, **wire}, objects, {*hal, *wire})
        with self.assertRaisesRegex(ValueError, "not in the image: libopus"):
            t25s.linked_sources(hal, t25s.linked_objects(MAP.replace("libopus_subset", "other")))

    def test_unused_sources_exist_and_the_start_keeps_nothing_alive(self):
        listed = set((ROOT / "components/portable_sources.txt").read_text().splitlines())
        self.assertEqual(set(t25s.UNUSED), set(t25s.PROFILES))
        for unused in t25s.UNUSED.values():
            self.assertLessEqual(unused, listed)
        start = (ROOT / "main/bootstrap/app_main.cpp").read_text()
        self.assertNotRegex(start, "gate_smoke|lease_owner|volatile")

    def test_oversized_image_and_ignored_option_fail(self):
        t25s.check_size(t25s.APP_LIMIT)
        with self.assertRaisesRegex(ValueError, "more than its"):
            t25s.check_size(t25s.APP_LIMIT + 1)
        t25s.check_config("# text\nCONFIG_A=y\n", "CONFIG_A=y\nCONFIG_B=y\n")
        with self.assertRaisesRegex(ValueError, "CONFIG_A=y"):
            t25s.check_config("CONFIG_A=y\n", "# CONFIG_A is not set\n")

    def test_layout_is_the_installed_one(self):
        lines = (ROOT / "profiles/base/partitions.csv").read_text().splitlines()
        ours = [[field.strip() for field in line.split(",")] for line in lines if line[0] != "#"]
        page = (ROOT / "docs/bench/identity.md").read_text()
        installed = re.findall(r"^\| `(\w+)` \| (\S+) \| `(\w+)` \| `(\w+)` \|", page, re.MULTILINE)
        self.assertEqual(len(installed), 7)
        # The page gives an app no subtype. It is the name of its slot.
        self.assertEqual([(name, f"{kind}/{subtype}", int(offset, 16), int(size, 16))
                          for name, kind, subtype, offset, size, _ in ours],
                         [(name, f"app/{name}" if kind == "app" else kind.replace("`", ""),
                           int(offset, 16), int(size, 16)) for name, kind, offset, size in installed])
        slots = [(0, 16 + i, *slot, b"ota") for i, slot in enumerate(t25s.SLOTS)]
        self.assertEqual(len(t25s.partitions(table(slots))), 2)
        for wrong in (slots[:1], [slots[0], (0, 0x20, *t25s.SLOTS[1], b"test")]):
            with self.assertRaisesRegex(ValueError, "app slots differ"):
                t25s.partitions(table(wrong))

    def test_hosted_job_builds_both_profiles_from_a_pinned_sdk(self):
        text = (ROOT / ".github/workflows/t25s.yml").read_text()
        workflow = yaml.safe_load(text)
        self.assertEqual(workflow[True], {"push": {"branches": ["main", "gate/**", "target/**"]},
                                          "pull_request": None})
        self.assertEqual(workflow["permissions"], {"contents": "read"})
        self.assertNotIn("secrets", text)
        job = workflow["jobs"]["build"]
        self.assertEqual(job["strategy"], {"fail-fast": False, "matrix": {"profile": list(t25s.PROFILES)}})
        self.assertRegex(job["container"], r"^espressif/idf@sha256:[0-9a-f]{64}$")
        self.assertFalse({"if", "continue-on-error", "permissions"} & set(job))
        self.assertIn("tools/build/t25s.py ${{ matrix.profile }}", job["steps"][1]["run"])


if __name__ == "__main__":
    unittest.main()
