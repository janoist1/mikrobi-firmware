"""FW-045. A fake robot and the common steps for the tests of the flash tools."""

import hashlib
import io
import json
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from dataclasses import asdict
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools import flash
from tools.flash import device as esptool
from tools.flash.formats import ABORTED, NEW, PENDING, SECTOR, VALID, next_boot, read_selection, sequence_crc

LAYOUT = flash.installed_layout()
SLOTS = (0x20000, 0x420000)
OTADATA = 0xD000
SECRET = b"synthetic private settings"
PORT = "/dev/synthetic"


def image(project, version, size=20_000, chip=9):
    data = bytearray(hashlib.sha256(version.encode()).digest() * (size // 32))
    data[:2], data[23] = b"\xe9\x01", 1
    struct.pack_into("<H", data, 12, chip)
    struct.pack_into("<II", data, 24, 0x3C000020, len(data) - 48)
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
RESCUE, OLDER = image(flash.LEGACY, flash.RESCUE.version), image(flash.LEGACY, "1.0.0")
RETURN_ONLY = ("--backup", "--app", "--manifest")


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


class FlashCase(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        release = flash.Release(flash.RESCUE.version, len(RESCUE), hashlib.sha256(RESCUE).hexdigest())
        for mock in (patch.multiple(flash, RESCUE=release,
                                    BOOTLOADER_SHA256=hashlib.sha256(Robot().flash[:0x8000]).hexdigest()),
                     patch.dict("os.environ", {"CI": "", "GITHUB_ACTIONS": ""}),
                     patch("sys.stdin", SimpleNamespace(isatty=lambda: True))):
            mock.start()
            self.addCleanup(mock.stop)
        self.robot, self.on_ask = Robot(), lambda: None
        self.files()

    def files(self, app=MIKROBI, layout=LAYOUT):
        """Fresh files for the present robot."""
        def save(name, data):
            (self.folder / name).write_bytes(data)
            return f"--{name}", str(self.folder / name)

        manifest = {"app": {"bytes": len(app), "sha256": hashlib.sha256(app).hexdigest()},
                    "layout": {"partitions": [asdict(row) for row in layout]}}
        self.options = dict([save("app", app), save("manifest", json.dumps(manifest).encode()),
                             save("rescue", RESCUE), save("backup", self.robot.flash)])

    def run_tool(self, *command, answer=None, without=()):
        prompts, output = [], io.StringIO()

        def ask(prompt):
            prompts.append(prompt)
            self.on_ask()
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
