# Flash tool for the T25S

`tools/flash` inspects the robot, writes one app into the inactive slot and selects one app. **Every command resets the robot, also a dry run.** The esptool part has never run against a device. Facts about the robot are in [identity](identity.md), the approvals in the [flash gate](../../../mikrobi-server/docs/MIGRATION.md#flash-gate).

## What can be written

The layout is `profiles/base/partitions.csv`. Anything else on the robot stops the tool.

| Range | Command | Limit |
|---|---|---|
| `0x20000`–`0x420000` or `0x420000`–`0x820000` | `write` | Only the slot that the bootloader would not start next, from its first byte. Whole 4 KiB sectors up to the end of the image |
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
| `--rescue` | `app.bin` of release 2.6.38, by the size and hash in identity |
| `--backup` | The owner's private dump of the whole flash, made with 2.6.38 running: size, layout, 2.6.38 selected and `VALID`. An older dump holds another app and is refused. Whether its settings are recent is not checked |
| `--bootloader` | The private dump of 12-17, whose bootloader was analysed. Only its first 32 KiB are used. It cannot be the same file as the backup |

Without `--execute` a command prints the exact range and writes nothing. With it, the operator types the action, the slot and the first 12 digits of the image SHA-256. Before the write the layout and the boot selection are read again. After it the chip reads the range back and compares a digest, and the whole boot selection is compared byte by byte.

Exit codes: 0 done, 1 refused, 2 device error before a write, 3 interrupted during or after a write.

`write mikrobi` and `select mikrobi` need all five files, the analysed bootloader, and 2.6.38 intact, selected and `VALID`. `write mikrobi` also refuses an inactive slot whose app is neither in the backup nor a Mikrobi app.

## First supervised session

1. Close the open rows in [identity](identity.md#unknowns-and-contradictions). Turn off legacy update offers. The owner makes the backup.
2. `inspect` with all files. Expect 2.6.38 in the next slot to start, `VALID`, and the reference bootloader.
3. `write mikrobi` dry, then with `--execute`. The robot restarts into 2.6.38.
4. `select mikrobi` dry, then with its own approval and `--execute`. The robot restarts into Mikrobi at once, as a trial.

**A trial ends at the next reset.** Mikrobi is selected as `NEW`. If it does not confirm itself, any reset returns to 2.6.38, and connecting this tool is a reset.

## The way back

| Situation | Do |
|---|---|
| Trial not confirmed | Reset the robot. The bootloader should start 2.6.38. This was never seen on this robot |
| 2.6.38 is in a slot, but not selected | `select legacy` |
| 2.6.38 is in no slot | `write legacy`, then `select legacy` |
| `write` was interrupted | The boot selection is unchanged. Repeat the command |
| `select` was interrupted | Do not reset. Repeat the command. The message names the app that the untouched entry selects |
| Both entries are lost | The bootloader tries `ota_0`. `select legacy` works, and the tool keeps the robot in download mode until then |

**2.6.38 is always selected as `VALID`.** As `NEW` it looks for a record of its own updater, does not find it and rejects itself. The tool cannot write `NEW` for it. A `VALID` app is not on trial: the bootloader does not return from it after a crash.

2.6.38 can return into either slot, because `select legacy` finds it. So the active slot never has to be overwritten, and the saved `otadata` in identity is a second way, not a requirement. This replaces its cases 2b and 2c.

After a return check version, slot and state on the filtered console, then Wi-Fi, wake word and one turn.

## Exceptions

The tool has no override. If a check refuses, stop and take the reason to the owner. A bare `esptool` command is an exception that needs its own written approval with command, range, reason and undo. `--erase-all`, `erase-flash`, `--force` and `espefuse burn-*` are never approved.

After a failed check of chip or layout, a device error or an interrupted write, the robot stays in download mode. If nothing was written, a power cycle starts it.
