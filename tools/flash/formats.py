"""The partition table, the boot selection and the app header, as the SDK v6.0.2 stores them."""

import csv
import hashlib
import re
import struct
import zlib
from dataclasses import dataclass

SECTOR = 0x1000
TABLE_OFFSET, TABLE_SIZE = 0x8000, 0xC00
BLANK_SEQ = 0xFFFFFFFF
STATES = {0: "NEW", 1: "PENDING_VERIFY", 2: "VALID", 3: "INVALID", 4: "ABORTED", 0xFFFFFFFF: "UNDEFINED"}
NEW, PENDING, VALID, INVALID, ABORTED = range(5)
CHIP_S3 = 9
KINDS = {("app", "ota_0"): (0, 0x10), ("app", "ota_1"): (0, 0x11), ("data", "ota"): (1, 0),
         ("data", "phy"): (1, 1), ("data", "nvs"): (1, 2), ("data", "0x82"): (1, 0x82)}


@dataclass(frozen=True)
class Partition:
    name: str
    type: int
    subtype: int
    offset: int
    size: int

    @property
    def end(self):
        return self.offset + self.size


def csv_table(text):
    rows = csv.reader((line for line in text.splitlines() if line and not line.startswith("#")),
                      skipinitialspace=True)
    return [Partition(name, *KINDS[kind, subtype], int(offset, 0), int(size, 0))
            for name, kind, subtype, offset, size, *_ in rows]


def binary_table(data):
    """The rows, after the checksum and the blank rest were checked."""
    rows = []
    for start in range(0, len(data) - 31, 32):
        entry = data[start:start + 32]
        if entry[:2] == b"\xeb\xeb":
            if entry[16:] != hashlib.md5(data[:start]).digest() or data[start + 32:].strip(b"\xff"):
                raise ValueError("the partition table is damaged")
            return rows
        magic, kind, subtype, offset, size, label, flags = struct.unpack("<HBBII16sI", entry)
        if magic != 0x50AA or flags:
            raise ValueError("the partition table has an unknown entry")
        rows.append(Partition(label.rstrip(b"\0").decode("ascii", "replace"), kind, subtype, offset, size))
    raise ValueError("the partition table has no checksum")


def sequence_crc(seq):
    return zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF)


@dataclass(frozen=True)
class Entry:
    seq: int = BLANK_SEQ
    state: int = 0xFFFFFFFF
    crc: int = 0xFFFFFFFF

    @property
    def sound(self):
        return self.seq not in (0, BLANK_SEQ) and self.crc == sequence_crc(self.seq)

    @property
    def slot(self):
        return (self.seq - 1) % 2

    def __str__(self):
        if self.seq == BLANK_SEQ:
            return "blank"
        state = STATES.get(self.state, f"state {self.state:#x}")
        return f"ota_{self.slot} {state}, sequence {self.seq}" if self.sound else "damaged"


def read_selection(data):
    entries = []
    for start in (0, SECTOR):
        seq, state, crc = struct.unpack_from("<I20xII", data, start)
        entries.append(Entry(seq, state, crc))
    return entries


def next_boot(entries):
    """Index of the entry that the bootloader follows at the next reset. None: it tries ota_0.

    A reset turns PENDING_VERIFY into ABORTED before the choice, so a trial ends here.
    """
    usable = [index for index, entry in enumerate(entries)
              if entry.sound and entry.state not in (PENDING, INVALID, ABORTED)]
    return max(usable, key=lambda index: entries[index].seq, default=None)


def select(entries, slot, state, fallback):
    """Sector to write, its content and the entry that rules if the write is interrupted.

    Only one sector is written. The other one should start `fallback` on its own.
    """
    def survivor(sector):
        remaining = [Entry() if index == sector else entry for index, entry in enumerate(entries)]
        index = next_boot(remaining)
        return None if index is None else remaining[index]

    def rank(sector):
        entry = survivor(sector)
        return entry is not None and entry.slot == fallback, entry is not None, sector != next_boot(entries)

    sector = max((0, 1), key=rank)
    kept = entries[1 - sector]
    seq = (kept.seq if kept.sound and kept.state not in (INVALID, ABORTED) else 0) + 1
    seq += (seq - 1) % 2 != slot
    if seq >= BLANK_SEQ:
        raise ValueError("the boot sequence number is exhausted")
    data = struct.pack("<I20sII", seq, b"\xff" * 20, state, sequence_crc(seq)).ljust(SECTOR, b"\xff")
    return sector, data, survivor(sector)


@dataclass(frozen=True)
class AppHeader:
    chip: int
    project: str
    version: str


def app_header(data):
    """None if there is no app. Names from a device are only passed on if they are plain."""
    if len(data) < 0x70 or data[0] != 0xE9 or data[0x20:0x24] != b"\x32\x54\xcd\xab":
        return None
    names = (data[start:start + 32].split(b"\0")[0].decode("ascii", "replace") for start in (0x50, 0x30))
    project, version = (name if re.fullmatch(r"[\w.+-]+", name, re.ASCII) else "unreadable" for name in names)
    return AppHeader(struct.unpack_from("<H", data, 12)[0], project, version)


def image_size(read, limit):
    """Length of the app that starts at 0, from its segment headers. None if there is no complete one.

    Only an image with an appended SHA-256 counts, so that the caller can check it.
    """
    start = read(0, 24)
    if start[0] != 0xE9 or not 0 < start[1] <= 16 or start[23] != 1:
        return None
    end = 24
    for _ in range(start[1]):
        if end + 8 > limit:
            return None
        end += 8 + struct.unpack("<4xI", read(end, 8))[0]
    end = (end // 16 + 1) * 16 + 32  # The checksum ends a block of 16 bytes, the hash follows.
    return end if end <= limit else None


def hash_matches(data):
    return hashlib.sha256(data[:-32]).digest() == data[-32:]


def check_image(data, project):
    header = app_header(data)
    if header is None or header.chip != CHIP_S3 or header.project != project:
        raise ValueError(f"the image is no {project} app for the ESP32-S3")
    if data[23] != 1 or not hash_matches(data):
        raise ValueError("the image is damaged or truncated")
    return header
