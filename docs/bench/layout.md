# Flash tool for the T25S

`tools/flash` inspects the robot, writes one app into the inactive slot and selects one app. **Every command resets the robot, also a dry run.** The esptool part has never run against a device. Facts about the robot are in [identity](identity.md), the approvals in the [flash gate](../../../mikrobi-server/docs/MIGRATION.md#flash-gate). **The release** is the installed legacy release, 2.6.40 today. Its version, size and digest are one record, `RESCUE` in `tools/flash/__init__.py`.

## What can be written

The layout is `profiles/base/partitions.csv`. Anything else on the robot stops the tool.

| Range | Command | Limit |
|---|---|---|
| `0x20000`–`0x420000` or `0x420000`–`0x820000` | `write` | From the first byte of the slot, whole 4 KiB sectors up to the end of the image. The slot that is not selected, and only after the app in the selected slot was proven complete by its hash. If the selected app is damaged, see [below](#a-damaged-selected-app) |
| `0xd000`–`0xe000` or `0xe000`–`0xf000` | `select` | One sector of the boot selection |
| Everything else, eFuses, whole-chip erase | None | No code path |

The tool never reads NVS, from the robot or from the backup. It prints no serial number, address or raw bytes.

## Commands

Run them from the repository root in the ESP-IDF v6.0.2 environment, at a terminal. They refuse to start in CI or without a terminal.

```text
python -m tools.flash inspect        --port <PORT> [files]
python -m tools.flash write  mikrobi --port <PORT> <files> [--execute]
python -m tools.flash select mikrobi --port <PORT> <files> [--execute]
python -m tools.flash write  legacy  --port <PORT> --rescue <A_APP> [--execute]
python -m tools.flash select legacy  --port <PORT> --rescue <A_APP> [--execute]
```

| File | What is checked |
|---|---|
| `--app`, `--manifest` | Prebuilt image and the `manifest.json` of its build: size, SHA-256, layout, ESP32-S3, project name, appended hash |
| `--rescue` | The archived app image of the release, by its size and SHA-256 |
| `--backup` | The owner's private dump of the whole flash, made with the release running: size, layout, the release selected and `VALID`. An older dump holds another app and is refused. Whether its settings are recent is not checked |

The bootloader needs no file: the tool reads its 32 KiB and compares the SHA-256 with the one of the analysed vendor bootloader, which is fixed in the code.

Without `--execute` a command prints the exact range and writes nothing. With it, the operator types the action, the slot and the first 12 digits of the image SHA-256. Before the write the layout and the boot selection are read again. After it the chip reads the range back and compares a digest, and the whole boot selection is compared byte by byte.

Exit codes: 0 done, 1 refused, 2 device error before a write, 3 anything that goes wrong once a write has started, whatever the cause. Then the robot stays in download mode.

`write mikrobi` and `select mikrobi` need all four files, the analysed bootloader, and the release intact, selected and `VALID`. `write mikrobi` also refuses an inactive slot whose app is neither in the backup nor a Mikrobi app, and prints which app is lost. **The first trial overwrites 2.6.38 in `ota_1`.** That is accepted: it stays in the archive.

## First supervised session

1. Close the open rows in [identity](identity.md#unknowns-and-contradictions). Turn off legacy update offers. The owner makes the backup.
2. `inspect` with all files. Expect 2.6.40 in `ota_0`, `VALID` and next to start, 2.6.38 in `ota_1`, and the analysed bootloader.
3. `write mikrobi` dry, then with `--execute`. The plan names `ota_1` and the loss of 2.6.38. The robot restarts into the release.
4. `select mikrobi` dry, then with its own approval and `--execute`. The robot restarts into Mikrobi at once, as a trial.

**A trial ends at the next reset.** Mikrobi is selected as `NEW`. If it does not confirm itself, any reset returns to the release, and connecting this tool is a reset.

## The way back

| Situation | Do |
|---|---|
| Trial not confirmed | Reset the robot. The bootloader should start the release. This was never seen on this robot |
| The release is in a slot, but not selected | `select legacy` |
| The release is in no slot | `write legacy`, then `select legacy` |
| `write` was interrupted | Leave the robot connected and powered. Repeat the command |
| `select` was interrupted | The same. The message names the app that the untouched entry selects |
| Both entries are lost | The bootloader tries `ota_0`. `select legacy` works, and the tool keeps the robot in download mode until then |

A repeated command does reset the chip, but into download mode, where neither the bootloader nor an app runs. What must not happen is a normal start: no reset button, no power cut.

**The release is always selected as `VALID`.** As `NEW` it looks for a record of its own updater, does not find it and rejects itself. The tool cannot write `NEW` for it. A `VALID` app is not on trial: the bootloader does not return from it after a crash.

The release can return into either slot, because `select legacy` finds it. So a working active slot never has to be overwritten.

### A damaged selected app

If the selected app is damaged, the bootloader starts the other slot. That slot looks inactive, but holds the last app that works. `write legacy` therefore reads the selected app back and checks its hash, which can take about 7 minutes.

| Selected slot | What `write legacy` does |
|---|---|
| Complete app | Writes the other slot |
| Damaged, and its boot entry is `VALID` | Writes the damaged slot, which the bootloader already skips. The other slot is not touched. **The release then starts without a `select`**, and the plan says so |
| Damaged, without a `VALID` entry | Refuses. It is not clear which app starts. Take it to the owner |

After a return check version, slot and state on the filtered console, then Wi-Fi, wake word and one turn.

## Exceptions

The tool has no override. If a check refuses, stop and take the reason to the owner. A bare `esptool` command is an exception that needs its own written approval with command, range, reason and undo. `--erase-all`, `erase-flash`, `--force` and `espefuse burn-*` are never approved.

After a failed check of chip or layout, a device error or an interrupted write, the robot stays in download mode. If nothing was written, a power cycle starts it.
