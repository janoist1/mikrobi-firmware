"""The one interface to the robot, and its implementation with the esptool of ESP-IDF v6.0.2."""

import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Protocol

VERSION = "5.7.0"  # The output that is parsed below was reviewed for this version.
TIMEOUT_S = 900


class DeviceError(Exception):
    """The device did not do what was asked. After a write, its flash is in an unknown state."""


@dataclass(frozen=True)
class Info:
    chip: str
    flash_mb: int
    secure_boot: bool
    encrypted: bool


class Device(Protocol):
    def info(self) -> Info: ...
    def read(self, offset: int, size: int) -> bytes: ...
    def matches(self, offset: int, data: bytes) -> bool:
        """The chip reads its flash back and compares a digest. Nothing is exported."""
    def write(self, offset: int, data: bytes) -> None:
        """Erases and writes the 4 KiB sectors of this range only."""
    def restart(self) -> None: ...


class Esptool:
    """Never tried on a robot. Each call is one esptool process, and the chip stays in download mode."""

    def __init__(self, port):
        self.port = port
        self.connected = False
        if self._run("version").stdout.split()[-1:] != [VERSION]:
            raise DeviceError(f"esptool {VERSION} is missing, use the environment of ESP-IDF v6.0.2")

    def info(self):
        security = self._call("get-security-info").stdout
        flash = self._call("flash-id").stdout
        chip = re.search(r"^Chip type:\s+(\S+)", flash, re.MULTILINE)
        size = re.search(r"^Detected flash size: (\d+)MB$", flash, re.MULTILINE)
        boot = re.search(r"^Secure Boot: (Enabled|Disabled)$", security, re.MULTILINE)
        encryption = re.search(r"^Flash Encryption: (Enabled|Disabled)$", security, re.MULTILINE)
        if not (chip and size and boot and encryption):
            raise DeviceError("esptool did not report chip, flash size and protection")
        return Info(chip[1], int(size[1]), boot[1] == "Enabled", encryption[1] == "Enabled")

    def read(self, offset, size):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "read.bin"
            self._call("read-flash", "--no-progress", hex(offset), hex(size), str(path))
            data = path.read_bytes()
        if len(data) != size:
            raise DeviceError("esptool returned a short read")
        return data

    def matches(self, offset, data):
        result = self._with_file("verify-flash", offset, data, check=False)
        if result.returncode and "Verification failed (digest mismatch)" not in result.stdout:
            self._fail("verify-flash", result)
        return result.returncode == 0

    def write(self, offset, data):
        self._with_file("write-flash", offset, data, "--no-progress")

    def restart(self):
        # The legacy notes say that an ordinary reset can leave this board in download mode.
        self._call("chip-id", after="watchdog-reset")

    def _with_file(self, command, offset, data, *options, check=True):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "data.bin"
            path.write_bytes(data)
            return self._call(command, *options, hex(offset), str(path), check=check)

    def _call(self, *command, after="no-reset", check=True):
        before = "no-reset" if self.connected else "default-reset"
        result = self._run("--chip", "esp32s3", "--port", self.port, "--before", before, "--after", after,
                           *command)
        if check and result.returncode:
            self._fail(command[0], result)
        self.connected = True
        return result

    def _run(self, *arguments):
        # Settings of the shell must not change what a command does.
        environment = {key: value for key, value in os.environ.items() if not key.startswith("ESPTOOL")}
        try:
            with tempfile.TemporaryDirectory() as folder:
                return subprocess.run([sys.executable, "-I", "-m", "esptool", *arguments], cwd=folder,
                                      env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                                      timeout=TIMEOUT_S)
        except (OSError, subprocess.TimeoutExpired) as error:
            raise DeviceError(f"esptool: {type(error).__name__}") from None

    def _fail(self, command, result):
        """Only the reason. The rest of the output has the address of the robot."""
        reason = re.search(r"A fatal error occurred: (.*)", result.stdout)
        text = reason[1].replace(self.port, "<port>") if reason else f"exit {result.returncode}"
        text = re.sub(r"(?i)\b[0-9a-f]{2}([:-]?[0-9a-f]{2}){5,7}\b", "<address>", text)
        raise DeviceError(f"esptool {command}: {text}")
