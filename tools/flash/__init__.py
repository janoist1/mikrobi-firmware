"""Inspect the T25S and, on request, write one app or select one app. See docs/bench/layout.md.

Without --execute nothing is written, but every command resets the robot.
"""

import argparse
import hashlib
import json
import os
import sys
from dataclasses import dataclass
from pathlib import Path

from .device import DeviceError, Esptool, Info
from .formats import (NEW, PENDING, SECTOR, TABLE_OFFSET, TABLE_SIZE, VALID, Partition, app_header,
                      binary_table, check_image, csv_table, next_boot, read_selection, select)

ROOT = Path(__file__).resolve().parents[2]
EXPECTED = Info("ESP32-S3", 16, False, False)
FLASH_SIZE = EXPECTED.flash_mb << 20
BOOTLOADER_SIZE = TABLE_OFFSET
APP_LIMIT = 3_670_016  # As in tools/build/t25s.py.
MIKROBI, LEGACY = "mikrobi_firmware", "xiaozhi"
# What a slot can hold, besides an app that is only known by its project name.
APP, RELEASE, BACKUP, BLANK = "the Mikrobi app", "release 2.6.38", "the backup", "blank"
# Release 2.6.38, docs/bench/identity.md. It is the only app that counts as a way back.
RESCUE_SIZE = 3_736_160
RESCUE_SHA256 = "7e35d008d487ac47358c4e40490543a76139c7187254dfdd5c1a47534a11b5b6"


class Refused(Exception):
    """A check failed. Nothing was written."""


class Interrupted(Exception):
    """A write did not end as planned."""


def require(condition, reason):
    if not condition:
        raise Refused(reason)


def installed_layout():
    return csv_table((ROOT / "profiles/base/partitions.csv").read_text())


@dataclass(frozen=True)
class Files:
    """The files of the operator, checked before the robot is touched. None if not given."""

    app: bytes | None = None
    rescue: bytes | None = None
    backup: Path | None = None
    bootloader: bytes | None = None


def region(path, offset, size):
    """A part of a private dump. The settings in it are never read."""
    with path.open("rb") as dump:
        dump.seek(offset)
        data = dump.read(size)
    require(len(data) == size, "a dump is too short")
    return data


def load_app(app, manifest, layout):
    facts = json.loads(manifest.read_text())
    data = app.read_bytes()
    require(facts["app"] == {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()},
            "the app differs from its manifest")
    require([Partition(**row) for row in facts["layout"]["partitions"]] == layout,
            "the manifest was built for another layout")
    require(len(data) <= APP_LIMIT, "the app is over its size limit")
    check_image(data, MIKROBI)
    return data


def load_rescue(path):
    data = path.read_bytes()
    require((len(data), hashlib.sha256(data).hexdigest()) == (RESCUE_SIZE, RESCUE_SHA256),
            "the rescue file is not the archived release 2.6.38")
    check_image(data, LEGACY)
    return data


def check_backup(path, layout, rescue):
    """A complete dump of the robot with 2.6.38 running. Older dumps hold another app."""
    require(path.stat().st_size == FLASH_SIZE, "the backup is no complete dump")
    require(binary_table(region(path, TABLE_OFFSET, TABLE_SIZE)) == layout, "the backup has another layout")
    entries = read_selection(region(path, named(layout, "otadata").offset, 2 * SECTOR))
    index = next_boot(entries)
    require(index is not None and entries[index].state == VALID, "the backup selects no confirmed app")
    slot = slots(layout)[entries[index].slot]
    require(region(path, slot.offset, len(rescue)) == rescue, "the backup does not run release 2.6.38")


def load_files(options, layout):
    require((options.app is None) == (options.manifest is None), "--app and --manifest belong together")
    app = load_app(options.app, options.manifest, layout) if options.app else None
    rescue = load_rescue(options.rescue) if options.rescue else None
    if options.backup:
        require(rescue is not None, "--backup needs --rescue")
        check_backup(options.backup, layout, rescue)
    bootloader = None
    if options.bootloader:
        require(not (options.backup and options.bootloader.samefile(options.backup)),
                "--bootloader must be the analysed dump, not the new backup")
        bootloader = region(options.bootloader, 0, BOOTLOADER_SIZE)
    return Files(app, rescue, options.backup, bootloader)


def named(layout, name):
    return next(row for row in layout if row.name == name)


def slots(layout):
    return [named(layout, "ota_0"), named(layout, "ota_1")]


@dataclass(frozen=True)
class Survey:
    """What the robot holds. `holds` has the known contents of each slot."""

    selection: bytes
    entries: list
    holds: list
    bootloader: bool | None

    @property
    def index(self):
        return next_boot(self.entries)

    @property
    def active(self):
        return 0 if self.index is None else self.entries[self.index].slot


def survey(device, files, layout, say):
    """Read-only. Stops at the first difference that makes the other offsets meaningless."""
    info = device.info()
    say(f"chip: {info.chip}, {info.flash_mb} MB, secure boot {'on' if info.secure_boot else 'off'}, "
        f"encryption {'on' if info.encrypted else 'off'}")
    require(info == EXPECTED, "this is not the expected chip, flash or protection")
    rows = binary_table(device.read(TABLE_OFFSET, TABLE_SIZE))
    if rows != layout:
        say(f"layout: DIFFERS, {len(rows)} rows, {len(set(layout) - set(rows))} expected rows are missing")
    require(rows == layout, "the partition table differs from profiles/base/partitions.csv")
    say("layout: as in profiles/base/partitions.csv")
    bootloader = None if files.bootloader is None else device.matches(0, files.bootloader)
    say("bootloader: " + {None: "not compared", True: "as in the reference", False: "DIFFERS"}[bootloader])

    selection = device.read(named(layout, "otadata").offset, 2 * SECTOR)
    entries = read_selection(selection)
    for index, entry in enumerate(entries):
        say(f"boot selection {index}: {entry}")
    holds = []
    for slot in slots(layout):
        known = {APP: files.app, RELEASE: files.rescue,
                 BACKUP: files.backup and region(files.backup, slot.offset, slot.size)}
        start = device.read(slot.offset, SECTOR)
        found = {label for label, data in known.items()
                 if data and data.startswith(start) and device.matches(slot.offset, data)}
        header = app_header(start)
        if header:
            text = f"{header.project} {header.version}"
            found.add(header.project)
        else:
            text = "no app"
            found |= set() if start.strip(b"\xff") else {BLANK}
        same = sorted(found & known.keys())
        say(f"{slot.name}: {text}" + (f", same as {', '.join(same)}" if same else ""))
        holds.append(found)
    result = Survey(selection, entries, holds, bootloader)
    say(f"next start: ota_{result.active}" + (" (no usable boot selection)" if result.index is None else ""))
    if any(entry.sound and entry.state == PENDING for entry in entries):
        say("note: an app was on trial. The reset for this command ended the trial.")
    return result


@dataclass(frozen=True)
class Plan:
    action: str
    slot: str
    digest: str
    offset: int
    data: bytes
    interrupted: str

    @property
    def end(self):
        """The flash is erased in whole sectors."""
        return self.offset + -(-len(self.data) // SECTOR) * SECTOR

    @property
    def phrase(self):
        return f"{self.action} {self.slot} {self.digest[:12]}"


def check_first(files, state):
    """Mikrobi is only written or selected while the way back is complete."""
    require(files.app is not None, "--app and --manifest are missing")
    require(files.rescue is not None and files.backup is not None and files.bootloader is not None,
            "the rescue files are missing: --rescue, --backup and --bootloader")
    require(state.bootloader, "the bootloader is not the one whose rollback was analysed")
    require(state.index is not None and state.entries[state.index].state == VALID
            and RELEASE in state.holds[state.active],
            "release 2.6.38 is not intact, selected and VALID")


def plan_write(target, files, state, layout):
    inactive = 1 - state.active
    if target == "mikrobi":
        check_first(files, state)
        require(APP not in state.holds[inactive], "this app is already in the inactive slot")
        # Anything else in the slot would be lost without a copy.
        require(state.holds[inactive] & {BACKUP, RELEASE, MIKROBI, BLANK},
                "the inactive slot holds an unknown app")
        data = files.app
    else:
        require(files.rescue is not None, "--rescue is missing")
        require(not any(RELEASE in found for found in state.holds),
                "release 2.6.38 is already in a slot, select it")
        data = files.rescue
    slot = slots(layout)[inactive]
    return Plan("write", slot.name, hashlib.sha256(data).hexdigest(), slot.offset, data,
                f"{slot.name} is incomplete. The boot selection is unchanged and ota_{state.active} stays "
                "selected. Repeat the command.")


def plan_select(target, files, state, layout):
    if target == "mikrobi":
        check_first(files, state)
        slot, data, value, fallback = 1 - state.active, files.app, NEW, state.active
        require(APP in state.holds[slot], "this app is not intact in the inactive slot")
    else:
        require(files.rescue is not None, "--rescue is missing")
        found = [slot for slot in (state.active, 1 - state.active) if RELEASE in state.holds[slot]]
        require(found, "release 2.6.38 is in no slot, write it first")
        # As NEW, 2.6.38 would look for the record of its own updater and reject itself.
        slot, data, value = found[0], files.rescue, VALID
        fallback = slot
        require(state.index is None or slot != state.active or state.entries[state.index].state != VALID,
                "release 2.6.38 is already selected and VALID")
    sector, content, survivor = select(state.entries, slot, value, fallback)
    if target == "mikrobi":
        require(survivor is not None and survivor.slot == fallback and survivor.state == VALID,
                "an interrupted selection would not return to release 2.6.38")
    return Plan("select", slots(layout)[slot].name, hashlib.sha256(data).hexdigest(),
                named(layout, "otadata").offset + sector * SECTOR, content,
                "Keep the robot in download mode, do not reset it, and repeat the command. " + (
                    f"The untouched entry selects ota_{survivor.slot}." if survivor
                    else "NO OTHER ENTRY IS USABLE: a reset now would try ota_0."))


def check_range(plan, state, layout):
    """The last gate before a write: one app slot, or one sector of the boot selection."""
    if plan.action == "write":
        slot = slots(layout)[1 - state.active]
        allowed = (plan.slot, plan.offset) == (slot.name, slot.offset) and plan.offset < plan.end <= slot.end
    else:
        first = named(layout, "otadata").offset
        allowed = (plan.action == "select" and plan.offset in (first, first + SECTOR)
                   and len(plan.data) == SECTOR)
    require(allowed, f"{plan.offset:#x}-{plan.end:#x} is outside the allowed range")


def execute(device, plan, state, layout, ask):
    check_range(plan, state, layout)
    try:
        answer = ask("A write can take minutes without any output. Power and cable are safe and the owner "
                     f"approved this step. Type '{plan.phrase}': ")
    except (EOFError, KeyboardInterrupt):
        answer = ""
    require(answer.strip() == plan.phrase, "not confirmed")
    selection = named(layout, "otadata").offset
    require(binary_table(device.read(TABLE_OFFSET, TABLE_SIZE)) == layout
            and device.read(selection, 2 * SECTOR) == state.selection, "the robot changed since the check")
    expected = state.selection
    if plan.action == "select":
        start = plan.offset - selection
        expected = expected[:start] + plan.data + expected[start + SECTOR:]
    try:
        device.write(plan.offset, plan.data)
        intact = device.matches(plan.offset, plan.data) and device.read(selection, 2 * SECTOR) == expected
    except (DeviceError, KeyboardInterrupt) as error:
        raise Interrupted(f"{error or 'stopped by the operator'}. {plan.interrupted}") from error
    if not intact:
        raise Interrupted(f"the flash differs from what was written. {plan.interrupted}")


def run(device, options, files, layout, say, ask):
    state = None
    try:
        state = survey(device, files, layout, say)
        if options.command == "inspect":
            return
        plan = {"write": plan_write, "select": plan_select}[options.command](
            options.target, files, state, layout)
        check_range(plan, state, layout)
        say(f"plan: {plan.phrase}\nerase and write: {plan.offset:#x}-{plan.end:#x} "
            f"({len(plan.data)} bytes of data), nothing else")
        if options.execute:
            execute(device, plan, state, layout, ask)
            say("written and verified")
        else:
            say("dry run, nothing was written")
    except (Interrupted, DeviceError):
        state = None  # Whatever is in the flash now, no reset may act on it.
        raise
    finally:
        restart(device, state, layout, say)


def restart(device, state, layout, say):
    """Leave download mode, unless the bootloader would have to guess."""
    try:
        if state is None or next_boot(read_selection(
                device.read(named(layout, "otadata").offset, 2 * SECTOR))) is None:
            say("the robot stays in download mode")
            return
        device.restart()
        say("the robot restarts")
    except DeviceError as error:
        say(f"the robot did not restart: {error}")


def parse(arguments):
    parser = argparse.ArgumentParser(prog="python -m tools.flash", description=__doc__)
    parser.add_argument("command", choices=("inspect", "write", "select"))
    parser.add_argument("target", nargs="?", choices=("mikrobi", "legacy"))
    parser.add_argument("--port", required=True)
    for name, text in (("app", "Mikrobi image"), ("manifest", "its manifest.json from tools/build/t25s.py"),
                       ("rescue", "app.bin of the archived release 2.6.38"),
                       ("backup", "private dump of the whole flash with 2.6.38 running"),
                       ("bootloader", "private dump whose bootloader was analysed")):
        parser.add_argument(f"--{name}", type=Path, help=text)
    parser.add_argument("--execute", action="store_true", help="write, after a typed confirmation")
    options = parser.parse_args(arguments)
    if (options.command == "inspect") != (options.target is None):
        parser.error("write and select need a target, inspect takes none")
    if options.command == "inspect" and options.execute:
        parser.error("inspect never writes")
    return options


def main(arguments, connect=Esptool, ask=input):
    options = parse(arguments)
    try:
        require(not (os.environ.get("CI") or os.environ.get("GITHUB_ACTIONS")), "never from CI")
        require(sys.stdin is not None and sys.stdin.isatty(), "a person at a terminal is required")
        layout = installed_layout()
        files = load_files(options, layout)
        run(connect(options.port), options, files, layout, print, ask)
    except Interrupted as error:
        print(f"INTERRUPTED: {error}", file=sys.stderr)
        return 3
    except (Refused, ValueError, KeyError, TypeError, OSError) as error:
        print(f"refused, nothing was written: {error}", file=sys.stderr)
        return 1
    except DeviceError as error:
        print(f"device error, nothing was written: {error}", file=sys.stderr)
        return 2
    return 0
