"""FW-045. The flash tools on a fake robot. No serial port and no esptool run against a device."""

import hashlib
import io
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from dataclasses import asdict, replace
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools import flash
from tools.flash import device as esptool
from tools.flash.formats import (ABORTED, BLANK_SEQ, INVALID, NEW, PENDING, SECTOR, VALID, Entry, next_boot,
                                 read_selection, select, sequence_crc)

LAYOUT = flash.installed_layout()
SLOTS = (0x20000, 0x420000)
OTADATA = 0xD000
SECRET = b"synthetic private settings"
PORT = "/dev/synthetic"


def image(project, version, size=20_000, chip=9):
    data = bytearray(hashlib.sha256(version.encode()).digest() * (size // 32))
    data[0], data[23] = 0xE9, 1
    struct.pack_into("<H", data, 12, chip)
    data[0x20:0x24] = b"\x32\x54\xcd\xab"
    data[0x30:0x70] = version.encode().ljust(32, b"\0") + project.encode().ljust(32, b"\0")
    return bytes(data) + hashlib.sha256(data).digest()


def table(rows=LAYOUT):
    data = b"".join(struct.pack("<HBBII16sI", 0x50AA, row.type, row.subtype, row.offset, row.size,
                                row.name.encode(), 0) for row in rows)
    return (data + b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(data).digest()).ljust(0xC00, b"\xff")


def entry(seq, state):
    return struct.pack("<I20sII", seq, b"\xff" * 20, state, sequence_crc(seq)).ljust(SECTOR, b"\xff")


MIKROBI, OTHER = image(flash.MIKROBI, "0.0.0"), image(flash.MIKROBI, "0.0.1")
RESCUE, OLDER = image(flash.LEGACY, "2.6.38"), image(flash.LEGACY, "2.6.36")


class Robot:
    """Flash that erases sectors, and the boot choice of the vendor bootloader."""

    def __init__(self, active=1, selection=None):
        self.chip = flash.EXPECTED
        self.flash = bytearray(b"\xff" * flash.FLASH_SIZE)
        self.put(0, b"vendor bootloader")
        self.put(0x8000, table())
        self.put(0x9000, SECRET)
        self.put(OTADATA, selection or entry(7 + active, VALID) + entry(6 + active, VALID))
        self.put(SLOTS[active], RESCUE)
        self.put(SLOTS[1 - active], OLDER)
        self.writes, self.restarts, self.fail_after, self.corrupt = [], 0, None, False

    def put(self, offset, data):
        self.flash[offset:offset + len(data)] = data

    def info(self):
        return self.chip

    def read(self, offset, size):
        assert not (offset < 0xD000 and offset + size > 0x9000), "read private settings"
        return bytes(self.flash[offset:offset + size])

    def matches(self, offset, data):
        return self.flash[offset:offset + len(data)] == data

    def write(self, offset, data):
        self.writes.append((offset, len(data)))
        end = offset + -(-len(data) // SECTOR) * SECTOR
        written = data if self.fail_after is None else data[:self.fail_after]
        self.put(offset, b"\xff" * (end - offset))
        self.put(offset, written)
        if self.corrupt:
            self.flash[offset + 5] ^= 1
        if self.fail_after is not None:
            raise esptool.DeviceError("synthetic cable fault")

    def restart(self):
        self.restarts += 1

    def boot(self):
        """Return slot and state of the started app, after the changes that the bootloader makes."""
        entries = read_selection(self.flash[OTADATA:OTADATA + 2 * SECTOR])
        for index, item in enumerate(entries):
            if item.state == PENDING:
                self.put(OTADATA + index * SECTOR, entry(item.seq, ABORTED))
        index = next_boot(entries)
        if index is None:
            return 0, None
        chosen = entries[index]
        if chosen.state == NEW:
            self.put(OTADATA + index * SECTOR, entry(chosen.seq, PENDING))
            return chosen.slot, PENDING
        return chosen.slot, chosen.state


class FlashTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        for mock in (patch.multiple(flash, RESCUE_SIZE=len(RESCUE),
                                    RESCUE_SHA256=hashlib.sha256(RESCUE).hexdigest()),
                     patch.dict("os.environ", {"CI": "", "GITHUB_ACTIONS": ""}),
                     patch("sys.stdin", SimpleNamespace(isatty=lambda: True))):
            mock.start()
            self.addCleanup(mock.stop)
        self.robot = Robot()
        self.files()

    def files(self, app=MIKROBI, layout=LAYOUT):
        """Fresh files for the present robot."""
        def save(name, data):
            (self.folder / name).write_bytes(data)
            return f"--{name}", str(self.folder / name)

        manifest = {"app": {"bytes": len(app), "sha256": hashlib.sha256(app).hexdigest()},
                    "layout": {"partitions": [asdict(row) for row in layout]}}
        self.options = dict([save("app", app), save("manifest", json.dumps(manifest).encode()),
                             save("rescue", RESCUE), save("backup", self.robot.flash),
                             save("bootloader", self.robot.flash[:0x8000])])

    def run_tool(self, *command, answer=None, without=()):
        prompts, output = [], io.StringIO()

        def ask(prompt):
            prompts.append(prompt)
            return prompt.split("'")[1] if answer is None else answer

        options = [part for pair in self.options.items() if pair[0] not in without for part in pair]
        with redirect_stdout(output), redirect_stderr(output):
            code = flash.main([*command, "--port", PORT, *options], lambda port: self.robot, ask)
        self.prompts, self.output = prompts, output.getvalue()
        self.assertNotIn(SECRET.decode(), self.output)
        return code

    def refused(self, reason, *command, **options):
        before = bytes(self.robot.flash)
        self.assertEqual(self.run_tool(*command, **options), 1, self.output)
        self.assertIn(reason, self.output)
        self.assertEqual((self.robot.writes, bytes(self.robot.flash)), ([], before))

    def done(self, *command, **options):
        self.assertEqual(self.run_tool(*command, "--execute", **options), 0, self.output)

    def test_recorded_facts(self):
        page = (ROOT / "docs/bench/identity.md").read_text()
        source = (ROOT / "tools/flash/__init__.py").read_text()
        digest = source.split('RESCUE_SHA256 = "')[1][:64]
        self.assertIn(f"| 3,736,160 | `{digest}` |", page)
        self.assertIn("RESCUE_SIZE = 3_736_160\n", source)
        self.assertEqual([row.offset for row in flash.slots(LAYOUT)], list(SLOTS))

    def test_inspect_reports_and_never_writes(self):
        self.assertEqual(self.run_tool("inspect"), 0, self.output)
        for line in ("ota_0: xiaozhi 2.6.36, same as the backup",
                     "ota_1: xiaozhi 2.6.38, same as release 2.6.38, the backup",
                     "boot selection 0: ota_1 VALID, sequence 8", "next start: ota_1",
                     "bootloader: as in the reference"):
            self.assertIn(line, self.output)
        self.assertEqual((self.robot.writes, self.robot.restarts), ([], 1))
        self.options = {}
        self.assertEqual(self.run_tool("inspect"), 0)
        self.assertIn("bootloader: not compared", self.output)

    def test_dry_run_is_the_default_and_names_the_exact_ranges(self):
        for active, start in ((1, 0x20000), (0, 0x420000)):
            self.robot = Robot(active)
            self.files()
            self.assertEqual(self.run_tool("write", "mikrobi"), 0, self.output)
            self.assertIn(f"erase and write: {start:#x}-{start + 0x5000:#x} (20032 bytes", self.output)
            self.assertEqual((self.robot.writes, self.prompts), ([], []))

    def test_trial_and_return_in_both_slot_orders(self):
        for active in (0, 1):
            self.robot = robot = Robot(active)
            self.files()
            before = bytes(robot.flash)
            self.done("write", "mikrobi")
            other = SLOTS[1 - active]
            self.assertEqual(robot.writes, [(other, len(MIKROBI))])
            self.assertEqual(robot.flash[:other], before[:other])
            self.assertEqual(robot.flash[other + 0x5000:], before[other + 0x5000:])
            self.assertEqual(robot.boot(), (active, VALID))  # Writing selects nothing.

            self.assertEqual(self.run_tool("select", "mikrobi"), 0)
            self.assertEqual(len(robot.writes), 1)
            self.done("select", "mikrobi")
            self.assertEqual(robot.writes[1:], [(OTADATA + SECTOR, SECTOR)])
            self.assertEqual(robot.boot(), (1 - active, PENDING))
            selected = bytes(robot.flash)
            self.assertEqual(robot.boot(), (active, VALID))  # An unconfirmed trial returns by itself.

            # A confirmed trial needs the explicit way back.
            robot.flash[:] = selected
            robot.put(OTADATA + SECTOR, entry(8 + active, VALID))
            self.assertEqual(robot.boot(), (1 - active, VALID))
            self.done("select", "legacy", without=("--backup", "--bootloader", "--app", "--manifest"))
            self.assertEqual(robot.boot(), (active, VALID))
            self.assertEqual(robot.boot(), (active, VALID))

    def test_release_returns_as_valid_into_the_other_slot(self):
        for active in (0, 1):
            self.robot = robot = Robot(active)
            robot.put(SLOTS[active], MIKROBI)
            robot.put(SLOTS[1 - active], OTHER.ljust(len(RESCUE), b"\xff"))
            self.refused("in no slot", "select", "legacy", "--execute")
            self.done("write", "legacy")
            self.assertEqual(robot.boot(), (active, VALID))
            robot.writes.clear()
            self.refused("already in a slot", "write", "legacy", "--execute")
            self.done("select", "legacy")
            self.assertEqual(robot.boot(), (1 - active, VALID))

    def test_release_selected_as_new_is_repaired(self):
        self.robot.put(OTADATA, entry(9, VALID) + entry(10, NEW))
        self.done("select", "legacy")
        self.assertEqual(self.robot.boot(), (1, VALID))
        self.robot.writes.clear()
        self.refused("already selected", "select", "legacy", "--execute")

    def test_way_back_is_complete_before_mikrobi_is_written(self):
        for missing in ("--rescue", "--backup", "--bootloader"):
            without = ("--rescue", "--backup") if missing == "--rescue" else (missing,)
            for command in ("write", "select"):
                self.refused("rescue files are missing", command, "mikrobi", "--execute", without=without)
        self.refused("--backup needs --rescue", "inspect", without=("--rescue",))
        self.refused("--app and --manifest", "write", "mikrobi", without=("--app", "--manifest"))
        self.refused("--rescue is missing", "write", "legacy", without=("--rescue", "--backup"))
        backup = self.folder / "backup"
        self.options["--bootloader"] = str(backup)
        self.refused("not the new backup", "write", "mikrobi")
        self.files()
        backup.write_bytes(self.robot.flash[:-1])
        self.refused("no complete dump", "write", "mikrobi")
        old = Robot()
        old.put(SLOTS[1], OLDER)
        backup.write_bytes(old.flash)
        self.refused("does not run release 2.6.38", "write", "mikrobi")
        backup.write_bytes(Robot(selection=entry(8, NEW) + entry(7, VALID)).flash)
        self.refused("no confirmed app", "write", "mikrobi")
        self.files()
        (self.folder / "rescue").write_bytes(OLDER)
        self.refused("not the archived release", "write", "legacy", without=("--backup",))
        (self.folder / "rescue").unlink()
        self.refused("No such file", "write", "legacy", without=("--backup",))

    def test_wrong_images_are_refused(self):
        for app, reason in ((image("xiaozhi", "1"), "no mikrobi_firmware app"),
                            (image(flash.MIKROBI, "1", chip=5), "no mikrobi_firmware app"),
                            (MIKROBI[:-64], "damaged or truncated"),
                            (image(flash.MIKROBI, "1", flash.APP_LIMIT), "over its size limit"),
                            (b"", "no mikrobi_firmware app")):
            self.files(app)
            self.refused(reason, "write", "mikrobi", "--execute")
        self.files()
        (self.folder / "app").write_bytes(OTHER)
        self.refused("differs from its manifest", "write", "mikrobi", "--execute")
        self.files(layout=LAYOUT[:-1])
        self.refused("built for another layout", "write", "mikrobi", "--execute")

    def test_largest_app_fits(self):
        self.files(image(flash.MIKROBI, "big", flash.APP_LIMIT - 32))
        self.done("write", "mikrobi")

    def test_wrong_robot_is_refused(self):
        for change in ({"chip": "ESP32-S2"}, {"flash_mb": 8}, {"secure_boot": True}, {"encrypted": True}):
            self.robot.chip = replace(flash.EXPECTED, **change)
            self.refused("not the expected chip", "write", "mikrobi", "--execute")
        self.robot.chip = flash.EXPECTED
        moved = [*LAYOUT[:-1], replace(LAYOUT[-1], size=0x6D0000)]
        for data, reason in ((table(moved), "differs from profiles"), (table(LAYOUT[:-1]), "differs from"),
                             (table()[:0xF0] + bytes(16) + table()[0x100:], "damaged"),
                             (b"\xff" * 0xC00, "unknown entry")):
            self.robot.put(0x8000, data)
            for command in (("write", "mikrobi"), ("select", "legacy")):
                self.refused(reason, *command, "--execute")
        self.robot.put(0x8000, table())
        self.robot.put(0, b"another bootloader")
        self.refused("not the one whose rollback", "write", "mikrobi", "--execute")

    def test_mikrobi_needs_the_release_intact_and_valid(self):
        for selection in (entry(8, NEW) + b"\xff" * SECTOR, b"\xff" * 2 * SECTOR,
                          entry(7, VALID) + entry(6, VALID), entry(8, INVALID) + entry(7, VALID)):
            self.robot = Robot(selection=selection)
            for command in ("write", "select"):
                self.refused("not intact, selected and VALID", command, "mikrobi", "--execute")
        self.robot = Robot()
        self.robot.flash[SLOTS[1] + 9_000] ^= 1
        self.refused("not intact", "write", "mikrobi", "--execute")

    def test_unknown_app_is_not_overwritten(self):
        self.robot.put(SLOTS[0], image("xiaozhi", "2.6.99"))
        self.refused("unknown app", "write", "mikrobi", "--execute")
        self.robot.put(SLOTS[0], b"\xff" * SECTOR)
        self.done("write", "mikrobi")
        self.robot.writes.clear()
        self.refused("already in the inactive slot", "write", "mikrobi", "--execute")

    def test_failed_write_keeps_the_selection_and_can_be_repeated(self):
        for sent in (0, 100, SECTOR, len(MIKROBI) - 1):
            self.robot = robot = Robot()
            robot.fail_after = sent
            self.assertEqual(self.run_tool("write", "mikrobi", "--execute"), 3)
            self.assertIn("ota_0 is incomplete", self.output)
            self.assertIn("synthetic cable fault", self.output)
            self.assertEqual((robot.restarts, robot.boot()), (0, (1, VALID)))
            robot.fail_after = None
            robot.writes.clear()
            self.refused("not intact in the inactive slot", "select", "mikrobi", "--execute")
            self.done("write", "mikrobi")
            self.assertTrue(robot.matches(SLOTS[0], MIKROBI))

    def test_silent_corruption_is_found_by_reading_back(self):
        self.robot.corrupt = True
        for command in (("write", "mikrobi"), ("write", "legacy")):
            if command[1] == "legacy":
                self.robot.put(SLOTS[1], OTHER)
            self.assertEqual(self.run_tool(*command, "--execute"), 3)
            self.assertIn("differs from what was written", self.output)
        self.robot = Robot()
        self.done("write", "mikrobi")
        self.robot.corrupt = True
        self.assertEqual(self.run_tool("select", "mikrobi", "--execute"), 3)
        self.assertEqual(self.robot.restarts, 1)

    def test_interrupted_selection_always_leaves_a_start(self):
        for active in (0, 1):
            self.robot = robot = Robot(active)
            self.files()
            self.done("write", "mikrobi")
            robot.fail_after = 0
            self.assertEqual(self.run_tool("select", "mikrobi", "--execute"), 3)
            self.assertIn(f"untouched entry selects ota_{active}", self.output)
            self.assertEqual(robot.boot(), (active, VALID))
            robot.fail_after = None
            self.done("select", "mikrobi")
            robot.put(OTADATA + SECTOR, entry(8 + active, VALID))
            robot.fail_after = 10
            self.assertEqual(self.run_tool("select", "legacy", "--execute"), 3)
            self.assertEqual(robot.boot(), (active, VALID))

    def test_selection_without_a_second_entry_warns_and_stays_in_download_mode(self):
        self.robot = robot = Robot(selection=b"\xff" * 2 * SECTOR)
        self.assertEqual(self.run_tool("inspect"), 0)
        self.assertIn("no usable boot selection", self.output)
        robot.fail_after = 0
        self.assertEqual(self.run_tool("select", "legacy", "--execute"), 3)
        self.assertIn("NO OTHER ENTRY IS USABLE", self.output)
        self.assertEqual(robot.restarts, 0)
        robot.fail_after = None
        self.done("select", "legacy")
        self.assertEqual((robot.restarts, robot.boot()), (1, (1, VALID)))

    def test_selection_never_touches_the_entry_it_falls_back_to(self):
        def item(seq, state):
            return Entry(seq, state, sequence_crc(seq))

        states = (NEW, PENDING, VALID, INVALID, ABORTED)
        pairs = [[item(a, x), item(b, y)] for a in (1, 4, 5) for b in (2, 3, 6) for x in states for y in states]
        for entries in [*pairs, [Entry(), Entry()], [Entry(8, VALID, 0), item(3, VALID)]]:
            for slot in (0, 1):
                sector, data, survivor = select(entries, slot, VALID, slot)
                after = list(entries)
                after[sector] = read_selection(data * 2)[0]
                self.assertEqual((next_boot(after), after[sector].slot), (sector, slot))
                usable = [entry for entry in entries if entry.sound and entry.state in (NEW, VALID)]
                self.assertEqual(survivor is None, not usable)
                if any(entry.slot == slot for entry in usable):
                    self.assertEqual(survivor.slot, slot)
        with self.assertRaisesRegex(ValueError, "exhausted"):
            select([item(BLANK_SEQ - 1, VALID), Entry()], 0, VALID, 0)

    def test_ranges_outside_the_allowed_ones_are_refused(self):
        state = flash.survey(self.robot, flash.Files(), LAYOUT, lambda text: None)
        whole = b"\0" * 0x400000
        flash.check_range(flash.Plan("write", "ota_0", "", SLOTS[0], whole, ""), state, LAYOUT)
        for action, slot, offset, data in (
                ("write", "ota_0", SLOTS[0], whole + b"\0"), ("write", "ota_0", SLOTS[0], b""),
                ("write", "ota_1", SLOTS[1], b"x"), ("write", "ota_0", SLOTS[0] + SECTOR, b"x"),
                ("write", "ota_0", 0, b"x"), ("write", "ota_0", 0x920000, b"x"),
                ("select", "ota_0", OTADATA - SECTOR, b"\0" * SECTOR),
                ("select", "ota_0", OTADATA + 2 * SECTOR, b"\0" * SECTOR),
                ("select", "ota_0", OTADATA + SECTOR, b"\0" * 2 * SECTOR),
                ("erase", "ota_0", OTADATA, b"\0" * SECTOR)):
            plan = flash.Plan(action, slot, "", offset, data, "")
            with self.assertRaisesRegex(flash.Refused, "outside the allowed range"):
                flash.execute(self.robot, plan, state, LAYOUT, self.fail)
        self.assertEqual(self.robot.writes, [])

    def test_confirmation_names_slot_and_image(self):
        phrase = f"write ota_0 {hashlib.sha256(MIKROBI).hexdigest()[:12]}"
        for answer in ("", "yes", phrase.replace("ota_0", "ota_1"), phrase[:-1]):
            self.refused("not confirmed", "write", "mikrobi", "--execute", answer=answer)
            self.assertIn(phrase, self.prompts[0])
        self.done("write", "mikrobi", answer=phrase)

        def swapped(prompt):
            self.robot.put(OTADATA, entry(9, VALID))
            return prompt.split("'")[1]

        options = [part for pair in self.options.items() for part in pair]
        self.robot.writes.clear()
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as errors:
            code = flash.main(["select", "mikrobi", "--execute", "--port", PORT, *options],
                              lambda port: self.robot, swapped)
        self.assertEqual((code, self.robot.writes), (1, []))
        self.assertIn("changed since the check", errors.getvalue())

    def test_no_robot_is_touched_from_ci_or_without_a_terminal(self):
        def connect(port):
            self.fail("connected")

        for command in (["inspect"], ["write", "mikrobi", "--execute"]):
            for name in ("CI", "GITHUB_ACTIONS"):
                with patch.dict("os.environ", {name: "true"}), redirect_stderr(io.StringIO()) as errors:
                    self.assertEqual(flash.main([*command, "--port", PORT], connect), 1)
                self.assertIn("never from CI", errors.getvalue())
            with patch("sys.stdin", io.StringIO()), redirect_stderr(io.StringIO()) as errors:
                self.assertEqual(flash.main([*command, "--port", PORT], connect), 1)
            self.assertIn("terminal is required", errors.getvalue())
        for command in (["erase", "mikrobi"], ["write"], ["inspect", "--execute"], ["write", "assets"]):
            with self.assertRaises(SystemExit), redirect_stderr(io.StringIO()):
                flash.main([*command, "--port", PORT], connect)


class EsptoolTest(unittest.TestCase):
    """Commands and parsing only, against made-up output."""

    def device(self, *results):
        calls, results = [], [(0, "5.7.0\n"), *results]

        def run(command, **options):
            calls.append(command[4:])
            self.assertFalse([key for key in options["env"] if key.startswith("ESPTOOL")])
            code, output = results.pop(0)
            if "read-flash" in command:
                Path(command[-1]).write_bytes(output)
                output = ""
            return subprocess.CompletedProcess(command, code, output)

        for mock in (patch.object(esptool.subprocess, "run", run),
                     patch.dict("os.environ", {"ESPTOOL_BAUD": "1"})):
            mock.start()
            self.addCleanup(mock.stop)
        return esptool.Esptool(PORT), calls

    def test_commands_stay_in_download_mode_and_never_erase(self):
        device, calls = self.device((0, b"ab"), (0, ""), (0, ""), (1, "Verification failed (digest mismatch)."),
                                    (0, ""))
        self.assertEqual(device.read(0xD000, 2), b"ab")
        device.write(0x20000, b"x")
        self.assertTrue(device.matches(0x20000, b"x"))
        self.assertFalse(device.matches(0x20000, b"x"))
        device.restart()
        resets = [(call[5], call[7]) for call in calls[1:]]
        self.assertEqual(resets, [("default-reset", "no-reset"), *[("no-reset", "no-reset")] * 3,
                                  ("no-reset", "watchdog-reset")])
        self.assertEqual(calls[2][8:11], ["write-flash", "--no-progress", "0x20000"])
        self.assertEqual(len(calls[2]), 12)
        for call in calls:
            self.assertFalse({"--force", "--erase-all", "erase-flash", "erase-region", "-e"} & set(call))

    def test_information_and_errors_hide_the_address(self):
        security = "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
        chip = "Chip type:          ESP32-S3 (QFN56) (revision v0.2)\nMAC: 00:00:5e:00:53:01\n"
        fault = f"MAC: 00:00:5e:00:53:01\nA fatal error occurred: 00:00:5e:00:53:01 lost on {PORT}\n"
        device, _ = self.device((0, security), (0, chip + "Detected flash size: 16MB\n"), (0, security), (0, chip),
                                (2, fault), (2, fault), (0, b"a"))
        self.assertEqual(device.info(), flash.EXPECTED)
        with self.assertRaisesRegex(esptool.DeviceError, "did not report"):
            device.info()
        for action in (device.write, device.matches):
            with self.assertRaisesRegex(esptool.DeviceError, ": <address> lost on <port>$"):
                action(0x20000, b"x")
        with self.assertRaisesRegex(esptool.DeviceError, "short read"):
            device.read(0xD000, 2)

    def test_another_version_or_a_hang_stops(self):
        with patch.object(esptool.subprocess, "run",
                          return_value=subprocess.CompletedProcess([], 0, "4.7.0\n")):
            with self.assertRaisesRegex(esptool.DeviceError, "5.7.0 is missing"):
                esptool.Esptool(PORT)
        with patch.object(esptool.subprocess, "run", side_effect=subprocess.TimeoutExpired("esptool", 1)):
            with self.assertRaisesRegex(esptool.DeviceError, "TimeoutExpired"):
                esptool.Esptool(PORT)


if __name__ == "__main__":
    unittest.main()
