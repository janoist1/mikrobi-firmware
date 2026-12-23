"""FW-045. Checks, plans and writes of the flash tools on a fake robot. No esptool process runs."""

import hashlib
import io
import unittest
from contextlib import redirect_stderr, redirect_stdout
from dataclasses import replace
from unittest.mock import patch

from flash_robot import (LAYOUT, MIKROBI, OLDER, OTADATA, OTHER, PORT, RESCUE, RETURN_ONLY, SLOTS, FlashCase,
                         Robot, entry, flash, image, table)
from tools.flash.formats import (ABORTED, BLANK_SEQ, INVALID, NEW, PENDING, SECTOR, VALID, Entry, next_boot,
                                 read_selection, select, sequence_crc)


class FlashTest(FlashCase):
    def test_inspect_reports_and_never_writes(self):
        self.assertEqual(self.run_tool("inspect"), 0, self.output)
        for line in ("ota_0: xiaozhi 1.0.0, same as the backup",
                     f"ota_1: xiaozhi {flash.RESCUE.version}, same as {flash.RELEASE}, the backup",
                     "boot selection 0: ota_1 VALID, sequence 8", "next start: ota_1",
                     "bootloader: the analysed one"):
            self.assertIn(line, self.output)
        self.assertEqual((self.robot.writes, self.robot.restarts), ([], 1))
        self.options = {}
        self.robot.put(0x7FFF, b"x")
        self.assertEqual(self.run_tool("inspect"), 0)
        self.assertIn("bootloader: DIFFERS", self.output)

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
            self.done("select", "legacy", without=RETURN_ONLY)
            self.assertEqual(robot.boot(), (active, VALID))
            self.assertEqual(robot.boot(), (active, VALID))

    def test_release_returns_as_valid_into_the_other_slot(self):
        for active in (0, 1):
            self.robot = robot = Robot(active)
            robot.put(SLOTS[active], MIKROBI)
            robot.put(SLOTS[1 - active], OTHER)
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
        for missing in ("--rescue", "--backup"):
            without = ("--rescue", "--backup") if missing == "--rescue" else (missing,)
            for command in ("write", "select"):
                self.refused("rescue files are missing", command, "mikrobi", "--execute", without=without)
        self.refused("--backup needs --rescue", "inspect", without=("--rescue",))
        self.refused("--app and --manifest", "write", "mikrobi", without=("--app", "--manifest"))
        self.refused("--rescue is missing", "write", "legacy", without=("--rescue", "--backup"))
        backup = self.folder / "backup"
        backup.write_bytes(self.robot.flash[:-1])
        self.refused("no complete dump", "write", "mikrobi")
        old = Robot()
        old.put(SLOTS[1], OLDER)
        backup.write_bytes(old.flash)
        self.refused(f"does not run {flash.RELEASE}", "write", "mikrobi")
        backup.write_bytes(Robot(selection=entry(8, NEW) + entry(7, VALID)).flash)
        self.refused("no confirmed app", "write", "mikrobi")
        self.files()
        (self.folder / "rescue").write_bytes(OLDER)
        self.refused("not the archived release", "write", "legacy", without=("--backup",))
        (self.folder / "rescue").unlink()
        self.refused("No such file", "write", "legacy", without=("--backup",))

    def test_wrong_images_are_refused(self):
        unhashed = bytearray(MIKROBI[:-32])
        unhashed[23] = 0
        for app, reason in ((bytes(unhashed) + hashlib.sha256(unhashed).digest(), "damaged or truncated"),
                            (image("xiaozhi", "1"), "no mikrobi_firmware app"),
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
        with self.assertRaisesRegex(flash.Refused, "was not checked"):
            flash.check_range(flash.Plan("write", "ota_0", "", SLOTS[0], b"x", ""), state, LAYOUT)
        state = replace(state, startable=True)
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


if __name__ == "__main__":
    unittest.main()
