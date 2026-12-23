"""FW-045. Failures around a write, the return to the legacy release, and the esptool backend."""

import errno
import subprocess
import unittest
from pathlib import Path
from unittest.mock import patch

from flash_robot import (LAYOUT, MIKROBI, OLDER, OTADATA, OTHER, PORT, RESCUE, RETURN_ONLY, ROOT, SLOTS,
                         FlashCase, Robot, entry, esptool, flash)
from tools.flash.formats import (BLANK_SEQ, INVALID, NEW, SECTOR, VALID, Entry, image_size, next_boot, select,
                                 sequence_crc)

RELEASE_FACTS = flash.RESCUE, flash.BOOTLOADER_SHA256
BLANK_SELECTION = b"\xff" * 2 * SECTOR


class RecoveryTest(FlashCase):
    def interrupted(self, *command, **options):
        self.assertEqual(self.run_tool(*command, "--execute", **options), 3, self.output)
        self.assertNotIn("nothing was written", self.output)

    def test_recorded_facts(self):
        page = (ROOT / "docs/bench/identity.md").read_text()
        release, bootloader = RELEASE_FACTS
        self.assertIn(f"| {release.size:,} | `{release.sha256}` |", page)
        self.assertIn(f"Release | `{release.version}`", page)
        self.assertIn(bootloader, page)
        self.assertEqual([row.offset for row in flash.slots(LAYOUT)], list(SLOTS))
        # A fixed value, because the fake uses the same function. From the CRC-32 of the ROM.
        self.assertEqual(sequence_crc(1), 0x4743989A)

    def test_todays_robot(self):
        """Release in ota_0 with sequence 5, an older one in ota_1 with sequence 4."""
        for selection in (entry(5, VALID) + entry(4, VALID), entry(4, VALID) + entry(5, VALID)):
            self.robot = robot = Robot(0, selection)
            self.files()
            self.done("write", "mikrobi")
            self.assertIn("lost from ota_1: xiaozhi 1.0.0", self.output)
            self.assertEqual(robot.writes[0][0], SLOTS[1])
            self.done("select", "mikrobi")
            self.assertEqual(robot.boot(), (1, 1))
            self.assertEqual(robot.boot(), (0, VALID))

    def test_any_error_after_the_start_of_a_write_is_an_interruption(self):
        errors = (OSError(errno.ENOSPC, "synthetic full disk"), ValueError("synthetic"), KeyboardInterrupt(),
                  UnicodeDecodeError("utf-8", b"\xff", 0, 1, "synthetic"), MemoryError())
        for step in ("write", "matches", "read"):
            for error in errors:
                for command in ("write", "select"):
                    self.robot = robot = Robot()
                    if command == "select":
                        robot.put(SLOTS[0], MIKROBI)
                    original = getattr(robot, step)

                    def fail(*arguments):
                        if step == "write" or robot.writes:
                            raise error
                        return original(*arguments)

                    with patch.object(robot, step, fail):
                        self.interrupted(command, "mikrobi")
                    self.assertIn("stays in download mode", self.output)
                    self.assertEqual(robot.restarts, 0)

    def test_a_failure_after_a_verified_write_does_not_deny_it(self):
        with patch.object(self.robot, "restart", side_effect=OSError(errno.ENOSPC, "synthetic")):
            self.done("write", "mikrobi")
        self.assertIn("did not restart: OSError", self.output)
        self.robot = Robot()
        real = print

        def broken(text, **options):
            if text == "written and verified":
                raise BrokenPipeError
            real(text, **options)

        with patch("builtins.print", broken):
            self.interrupted("write", "mikrobi")
        self.assertIn("the write was verified, then came BrokenPipeError", self.output)

    def test_interrupted_write_can_be_repeated_after_any_length(self):
        for sent in (1, 60, 100, SECTOR + 1):
            self.robot = robot = Robot()
            robot.fail_after = sent
            self.interrupted("write", "mikrobi")
            robot.fail_after = None
            self.done("write", "mikrobi")
            self.assertTrue(robot.matches(SLOTS[0], MIKROBI))
        robot = self.robot = Robot()
        robot.put(SLOTS[0], b"\xe9\x02".ljust(SECTOR, b"\xff"))
        self.refused("unknown app", "write", "mikrobi", "--execute")

    def test_change_during_the_confirmation_is_found(self):
        for offset, data in ((0x8000, b"\xff"), (OTADATA + SECTOR, entry(3, VALID))):
            self.robot = robot = Robot()
            self.on_ask = lambda: robot.put(offset, data)
            self.assertEqual(self.run_tool("write", "mikrobi", "--execute"), 1, self.output)
            self.assertEqual(robot.writes, [])

    def test_change_of_the_other_boot_entry_is_found(self):
        for command in ("write", "select"):
            self.robot = robot = Robot()
            if command == "select":
                robot.put(SLOTS[0], MIKROBI)
            write = robot.write

            def spill(offset, data):
                write(offset, data)
                robot.put(OTADATA, entry(3, VALID))  # The entry of the release.

            with patch.object(robot, "write", spill):
                self.interrupted(command, "mikrobi")
            self.assertIn("differs from what was written", self.output)

    def test_an_unsafe_survivor_is_refused(self):
        self.robot.put(SLOTS[0], MIKROBI)
        for survivor in (None, Entry(7, VALID, sequence_crc(7)), Entry(8, NEW, sequence_crc(8))):
            with patch.object(flash, "select", return_value=(1, entry(9, NEW), survivor)):
                self.refused("an interrupted selection", "select", "mikrobi", "--execute")

    def test_one_wrong_read_never_condemns_a_working_app(self):
        for active in (0, 1):
            for wrong in (0, 9_000):  # In the header and in the hashed part.
                self.robot = robot = Robot(active)
                robot.put(SLOTS[active], OTHER)
                robot.put(SLOTS[1 - active], b"\xff" * len(OLDER))
                read = robot.read

                def misread(offset, size):
                    data = bytearray(read(offset, size))
                    place = SLOTS[active] + wrong - offset
                    if offset >= SLOTS[active] and 0 <= place < size:
                        data[place] ^= 1
                    return bytes(data)

                with patch.object(robot, "read", misread):
                    self.refused("reads differently", "write", "legacy", "--execute", without=RETURN_ONLY)

    def test_a_closed_output_cannot_hide_an_interrupted_write(self):
        for command in ("write", "select"):
            self.robot = robot = Robot()
            if command == "select":
                self.done("write", "mikrobi")
                robot.writes.clear()
            robot.fail_after, restarts = 100, robot.restarts

            def closed(*text, file=None):
                if robot.writes and file is None:
                    raise BrokenPipeError
                print(*text, file=file)

            with patch.object(flash, "print", closed, create=True):
                self.interrupted(command, "mikrobi")
            self.assertEqual(robot.restarts, restarts)

    def test_return_never_erases_the_last_app_that_starts(self):
        for active in (0, 1):
            damaged = bytearray(OTHER)
            damaged[9_000] ^= 1
            for content in (bytes(damaged), OTHER[:9_000], b"", b"\xe9" + bytes(100)):
                self.robot = robot = Robot(active)
                robot.put(SLOTS[active], content.ljust(len(RESCUE), b"\xff"))
                before = bytes(robot.flash)
                robot.fail_after = 5_000
                self.interrupted("write", "legacy", without=RETURN_ONLY)
                self.assertIn(f"ota_{active}: DAMAGED", self.output)
                self.assertIn("starts right after the write", self.output)
                robot.fail_after = None
                self.done("write", "legacy", without=RETURN_ONLY)
                other = SLOTS[1 - active]
                self.assertEqual(robot.flash[other:other + 0x400000], before[other:other + 0x400000])
                self.assertTrue(robot.matches(SLOTS[active], RESCUE))
                self.assertEqual(robot.boot(), (active, VALID))

    def test_return_is_refused_if_the_free_slot_is_not_clear(self):
        for selection in (BLANK_SELECTION, entry(9, NEW) + entry(8, INVALID)):
            self.robot = robot = Robot(selection=selection)
            robot.put(SLOTS[0], b"\xff" * len(OLDER))
            robot.put(SLOTS[1], OLDER)
            self.refused("could lose the last app", "write", "legacy", "--execute", without=RETURN_ONLY)
        robot.put(SLOTS[0], OTHER)  # ota_0 starts, so ota_1 is free.
        robot.put(OTADATA, BLANK_SELECTION)
        robot.restarts = 0
        self.done("write", "legacy", without=RETURN_ONLY)
        self.assertEqual((robot.writes[0][0], robot.restarts), (SLOTS[1], 0))
        self.done("select", "legacy", without=RETURN_ONLY)
        self.assertEqual(robot.boot(), (1, VALID))

    def test_image_size_follows_the_segments(self):
        def size(data, limit=0x400000):
            return image_size(lambda offset, count: data[offset:offset + count].ljust(count, b"\xff"), limit)

        self.assertEqual((size(RESCUE), size(RESCUE, len(RESCUE))), (len(RESCUE), len(RESCUE)))
        self.assertIsNone(size(RESCUE, len(RESCUE) - 1))
        for index, value in ((0, 0), (1, 0), (1, 17), (1, 16), (23, 0)):
            data = bytearray(RESCUE)
            data[index] = value
            self.assertIsNone(size(bytes(data)), (index, value))

    def test_undefined_counts_and_a_rejected_sequence_does_not(self):
        def item(seq, state):
            return Entry(seq, state, sequence_crc(seq))

        self.assertEqual(next_boot([item(4, 0xFFFFFFFF), item(3, VALID)]), 0)
        # Sector 0 falls to the new entry, and the high sequence that stays was rejected before.
        sector, data, _ = select([item(3, VALID), item(BLANK_SEQ - 1, INVALID)], 0, VALID, 0)
        self.assertEqual((sector, data[:4]), (1, b"\x05\0\0\0"))
        sector, data, _ = select([item(BLANK_SEQ - 1, INVALID), item(BLANK_SEQ - 2, INVALID)], 0, VALID, 0)
        self.assertEqual(data[:4], b"\x01\0\0\0")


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
            self.assertEqual((options["encoding"], options["errors"]), ("utf-8", "replace"))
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
        for call in calls[1:]:
            self.assertEqual(call[:4], ["--chip", "esp32s3", "--port", PORT])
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
