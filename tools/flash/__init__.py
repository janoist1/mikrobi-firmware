"""Inspect the T25S and, on request, write one app or select one app. See docs/bench/layout.md.

Without --execute nothing is written, but every command resets the robot.
"""

import argparse
import hashlib
import json
import os
import sys
from dataclasses import dataclass, replace
from pathlib import Path

from .device import DeviceError, Esptool, Info
from .formats import (NEW, PENDING, SECTOR, TABLE_OFFSET, TABLE_SIZE, VALID, Partition, app_header,
                      binary_table, check_image, csv_table, hash_matches, image_size, next_boot,
                      read_selection, select)

ROOT = Path(__file__).resolve().parents[2]
EXPECTED = Info("ESP32-S3", 16, False, False)
FLASH_SIZE = EXPECTED.flash_mb << 20
BOOTLOADER_SIZE = TABLE_OFFSET
APP_LIMIT = 3_670_016  # As in tools/build/t25s.py.
MIKROBI, LEGACY = "mikrobi_firmware", "xiaozhi"
# SHA-256 of the first 32 KiB of the flash, the vendor bootloader whose rollback was analysed.
BOOTLOADER_SHA256 = "cdd07d2dc55f16e84734e28c5b6d316a758f6938a18c9c0a3a5e6041fea055db"


@dataclass(frozen=True)
class Release:
    version: str
    size: int
    sha256: str


# The installed legacy release, docs/bench/identity.md. It is the only app that counts as a way back.
RESCUE = Release("2.6.40", 3_744_656, "16c249587c6b1b1efd11a026a925aea862909376847f4d29059f55d7fa9617ff")
RELEASE = f"release {RESCUE.version}"
# What else a slot can hold, besides an app that is only known by its project name.
APP, BACKUP, UNFINISHED = "the Mikrobi app", "the backup", "nothing complete"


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
    require((len(data), hashlib.sha256(data).hexdigest()) == (RESCUE.size, RESCUE.sha256),
            f"the rescue file is not the archived {RELEASE}")
    check_image(data, LEGACY)
    return data


def check_backup(path, layout, rescue):
    """A complete dump of the robot with the release running. Older dumps hold another app."""
    require(path.stat().st_size == FLASH_SIZE, "the backup is no complete dump")
    require(binary_table(region(path, TABLE_OFFSET, TABLE_SIZE)) == layout, "the backup has another layout")
    entries = read_selection(region(path, named(layout, "otadata").offset, 2 * SECTOR))
    index = next_boot(entries)
    require(index is not None and entries[index].state == VALID, "the backup selects no confirmed app")
    slot = slots(layout)[entries[index].slot]
    require(region(path, slot.offset, len(rescue)) == rescue, f"the backup does not run {RELEASE}")


def load_files(options, layout):
    require((options.app is None) == (options.manifest is None), "--app and --manifest belong together")
    app = load_app(options.app, options.manifest, layout) if options.app else None
    rescue = load_rescue(options.rescue) if options.rescue else None
    if options.backup:
        require(rescue is not None, "--backup needs --rescue")
        check_backup(options.backup, layout, rescue)
    return Files(app, rescue, options.backup)


def named(layout, name):
    return next(row for row in layout if row.name == name)


def slots(layout):
    return [named(layout, "ota_0"), named(layout, "ota_1")]


@dataclass(frozen=True)
class Survey:
    """What the robot holds. `holds` has the known contents of each slot, `names` a text for it."""

    selection: bytes
    entries: list
    holds: list
    names: list
    bootloader: bool
    startable: bool | None = None  # The selected slot has a complete app. None: not checked.

    @property
    def index(self):
        return next_boot(self.entries)

    @property
    def active(self):
        """The slot that the bootloader tries first."""
        return 0 if self.index is None else self.entries[self.index].slot

    @property
    def target(self):
        """The only slot that may be written, once `startable` is known.

        If the selected app is damaged, the bootloader has started the other slot. That one is then
        the last app that works, and the damaged one is the free slot.
        """
        return 1 - self.active if self.startable else self.active


def startable(device, slot):
    """Whether the bootloader can start this slot. Reads the whole app, which takes minutes."""
    seen = []

    def read(offset, size):
        seen.append((slot.offset + offset, device.read(slot.offset + offset, size)))
        return seen[-1][1]

    size = image_size(read, slot.size)
    if size is not None and hash_matches(read(0, size)):
        return True
    # A healthy app that was read wrong must not be erased as a damaged one.
    require(all(device.matches(offset, data) for offset, data in seen),
            "the selected app reads differently each time, repeat the command")
    return False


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
    bootloader = hashlib.sha256(device.read(0, BOOTLOADER_SIZE)).hexdigest() == BOOTLOADER_SHA256
    say("bootloader: " + ("the analysed one" if bootloader else "DIFFERS from the analysed one"))

    selection = device.read(named(layout, "otadata").offset, 2 * SECTOR)
    entries = read_selection(selection)
    for index, entry in enumerate(entries):
        say(f"boot selection {index}: {entry}")
    holds, names = [], []
    for slot in slots(layout):
        known = {APP: files.app, RELEASE: files.rescue,
                 BACKUP: files.backup and region(files.backup, slot.offset, slot.size)}
        start = device.read(slot.offset, SECTOR)
        found = {label for label, data in known.items()
                 if data and data.startswith(start) and device.matches(slot.offset, data)}
        header = app_header(start)
        begun = start.rstrip(b"\xff")
        if header:
            text = f"{header.project} {header.version}"
            found.add(header.project)
        else:
            text = "no app"
        # Blank, or the first bytes of this app from an interrupted write.
        if not begun or (files.app and files.app.startswith(begun)):
            found.add(UNFINISHED)
        same = sorted(found & known.keys())
        say(f"{slot.name}: {text}" + (f", same as {', '.join(same)}" if same else ""))
        holds.append(found)
        names.append(text)
    result = Survey(selection, entries, holds, names, bootloader)
    say(f"next start: ota_{result.active}" + (" (no usable boot selection)" if result.index is None else ""))
    if any(entry.sound and entry.state == PENDING for entry in entries):
        say("note: an app was on trial. The reset for this command ended the trial.")
    return result


REPEAT = ("Leave the robot connected, do not press reset or cut the power, and repeat the command. It "
          "resets the chip into download mode, where no app starts.")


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
    require(files.rescue is not None and files.backup is not None,
            "the rescue files are missing: --rescue and --backup")
    require(state.bootloader, "the bootloader is not the one whose rollback was analysed")
    require(state.index is not None and state.entries[state.index].state == VALID
            and RELEASE in state.holds[state.active],
            f"{RELEASE} is not intact, selected and VALID")


def plan_write(target, files, state, layout):
    if target == "mikrobi":
        check_first(files, state)  # Has compared the selected app with the archive.
        found = state.holds[state.target]
        require(APP not in found, "this app is already in the inactive slot")
        # Anything else in the slot would be lost without a copy.
        require(found & {BACKUP, RELEASE, MIKROBI, UNFINISHED}, "the inactive slot holds an unknown app")
        data = files.app
    else:
        data = files.rescue
        # The other slot may hold the app that runs. The damaged one is free, as the bootloader
        # already skips it. But without a VALID entry it is not clear what would start there.
        require(state.startable or (state.index is not None and state.entries[state.index].state == VALID),
                f"ota_{state.active} would start next, but holds no complete app and no VALID selection. "
                "Writing either slot could lose the last app that starts")
    slot = slots(layout)[state.target]
    return Plan("write", slot.name, hashlib.sha256(data).hexdigest(), slot.offset, data,
                f"{slot.name} is incomplete. The boot selection and the other slot are unchanged. " + REPEAT)


def check_return(files, state):
    require(files.rescue is not None, "--rescue is missing")
    require(not any(RELEASE in found for found in state.holds), f"{RELEASE} is already in a slot, select it")


def plan_select(target, files, state, layout):
    if target == "mikrobi":
        check_first(files, state)
        slot, data, value, fallback = 1 - state.active, files.app, NEW, state.active
        require(APP in state.holds[slot], "this app is not intact in the inactive slot")
    else:
        require(files.rescue is not None, "--rescue is missing")
        found = [slot for slot in (state.active, 1 - state.active) if RELEASE in state.holds[slot]]
        require(found, f"{RELEASE} is in no slot, write it first")
        # As NEW, the release would look for the record of its own updater and reject itself.
        slot, data, value = found[0], files.rescue, VALID
        fallback = slot
        require(state.index is None or slot != state.active or state.entries[state.index].state != VALID,
                f"{RELEASE} is already selected and VALID")
    sector, content, survivor = select(state.entries, slot, value, fallback)
    if target == "mikrobi":
        require(survivor is not None and survivor.slot == fallback and survivor.state == VALID,
                f"an interrupted selection would not return to {RELEASE}")
    return Plan("select", slots(layout)[slot].name, hashlib.sha256(data).hexdigest(),
                named(layout, "otadata").offset + sector * SECTOR, content,
                REPEAT + (f" The untouched entry selects ota_{survivor.slot}." if survivor
                          else " NO OTHER ENTRY IS USABLE: a normal start now would try ota_0."))


def check_range(plan, state, layout):
    """The last gate before a write: one app slot, or one sector of the boot selection."""
    if plan.action == "write":
        require(state.startable is not None, "the selected slot was not checked")
        slot = slots(layout)[state.target]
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
    except BaseException as error:  # Whatever it was, the flash may have changed.
        reason = error if isinstance(error, DeviceError) else type(error).__name__
        raise Interrupted(f"{reason}. {plan.interrupted}") from error
    if not intact:
        raise Interrupted(f"the flash differs from what was written. {plan.interrupted}")


def make_plan(device, options, files, state, layout, say):
    if options.command == "write":
        selected = state.holds[state.active]
        if options.target == "mikrobi":
            complete = RELEASE in selected
        else:
            check_return(files, state)
            say(f"reading ota_{state.active} back, this can take minutes")
            complete = APP in selected or startable(device, slots(layout)[state.active])
            say(f"ota_{state.active}: " + ("complete" if complete else "DAMAGED, the bootloader skips it"))
        state = replace(state, startable=complete)
    plan = {"write": plan_write, "select": plan_select}[options.command](options.target, files, state, layout)
    check_range(plan, state, layout)
    say(f"plan: {plan.phrase}\nerase and write: {plan.offset:#x}-{plan.end:#x} "
        f"({len(plan.data)} bytes of data), nothing else")
    if plan.action == "write":
        say(f"lost from {plan.slot}: {state.names[state.target]}")
        if state.target == state.active:
            say(f"{plan.slot} is selected already, so {RELEASE} starts right after the write")
    return plan, state


def run(device, options, files, layout, say, ask):
    state, written, interrupted = None, False, None
    try:
        try:
            state = survey(device, files, layout, say)
            if options.command == "inspect":
                return
            plan, state = make_plan(device, options, files, state, layout, say)
            if options.execute:
                execute(device, plan, state, layout, ask)
                written = True
            say("written and verified" if written else "dry run, nothing was written")
        except (Interrupted, DeviceError) as error:
            state = None  # Whatever is in the flash now, no reset may act on it.
            interrupted = error if isinstance(error, Interrupted) else None
            raise
        finally:
            restart(device, state, layout, say)
    except Exception as error:
        if written:
            raise Interrupted(f"the write was verified, then came {type(error).__name__}") from error
        if interrupted is not None:  # A later error, such as a closed output, must not hide it.
            raise interrupted from error if error is not interrupted else interrupted.__cause__
        raise


def restart(device, state, layout, say):
    """Leave download mode, unless the bootloader would have to guess."""
    try:
        if state is None or next_boot(read_selection(
                device.read(named(layout, "otadata").offset, 2 * SECTOR))) is None:
            say("the robot stays in download mode")
            return
        device.restart()
        say("the robot restarts")
    except (DeviceError, OSError, ValueError) as error:
        say(f"the robot did not restart: {type(error).__name__}")


def parse(arguments):
    parser = argparse.ArgumentParser(prog="python -m tools.flash", description=__doc__)
    parser.add_argument("command", choices=("inspect", "write", "select"))
    parser.add_argument("target", nargs="?", choices=("mikrobi", "legacy"))
    parser.add_argument("--port", required=True)
    for name, text in (("app", "Mikrobi image"), ("manifest", "its manifest.json from tools/build/t25s.py"),
                       ("rescue", f"app image of the archived {RELEASE}"),
                       ("backup", f"private dump of the whole flash with {RELEASE} running")):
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
