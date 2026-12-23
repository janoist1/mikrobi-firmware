# T25S installed state A and the way back

FW-001, offline review of 2026-12-23, brought up to date by FW-045 on the same day after release 2.6.40 was installed. No device was read. **Record** means the device record in `D/team/WORK.md` of 12-23, which FW-045 did not recheck on the robot. Paths use the [legacy prefixes](../TASKS.md#legacy-path-legend). `R` is `releases/` and `K` is `firmware/builds/` in the legacy workspace. All dates are 2026.

**F** is a fact, read from the named file or from a dated record. **I** is an inference. **U** is unknown. A fact about the device is only as fresh as its date, so FW-045 confirms every one before a write.

**First write: blocked.** Rows 1–6 and 15 under [Unknowns](#unknowns-and-contradictions) and the owner's confirmation of this page are open.

## Identity of A

| Item | Value | Mark | Source and date |
|---|---|---|---|
| Release | `2.6.40`, project `xiaozhi`, board `ai-chatbot-t25s` | F | `K/2.6.40/2.6.40.bin`, app description |
| Installed | 2.6.40 since 12-23 12:41, written over USB. It started from `ota_0`, joined Wi-Fi and reached the server. On its first start the camera driver crashed once and the robot restarted by itself. Such a reset would end a Mikrobi trial | F, record | Record |
| Slots | `ota_0`: 2.6.40, sequence 5, `VALID`, runs. `ota_1`: 2.6.38, sequence 4, `VALID` | F, record | Record, the sequence numbers from the coordinator on 12-23 |
| Slot history | r35b, 2.6.36 and 2.6.38 before it. 2.6.37 was skipped, 2.6.39 has no record of an install | F, record | `D/NOTES.md`, 12-21, and the record |
| SDK | ESP-IDF v6.0.2 | F | App description of 2.6.40 |
| Chip | ESP32-S3 rev v0.2 | F | `D/bootlog-ours-2.6.0.txt`, 12-17 |
| Memory | 16 MB quad flash, 8 MB octal PSRAM at 80 MHz | F | `D/NOTES.md` and the same boot log, 12-17 |
| Protection | Secure boot off, flash encryption off, download mode open | F | `D/NOTES.md`, eFuse read of 12-17 |
| Wake models | Two microWakeWord models inside the app | F | `F/build-host` of 2.6.38, 12-21 |
| Server side | Legacy add-on config `0.1.3`, server fork `ec7a1a35`, deployed 12-22 16:48 | F, record | `H/ha-addons/ai_robot_server`, `D/NOTES.md` |

## Layout

`B/partitions.csv` equals the tables built with 2.6.38 and 2.6.40 (`K/2.6.40/partition-table.bin`). Its header says it was copied from the stock flash. OTA does not write the table, so the same table on the device is an inference.

| Partition | Type | Offset | Size | End | Role |
|---|---|---|---|---|---|
| (bootloader) | – | `0x0` | up to `0x8000` | `0x8000` | Vendor bootloader, never write |
| (table) | – | `0x8000` | `0x1000` | `0x9000` | Never write |
| `nvs` | data/nvs | `0x9000` | `0x4000` | `0xd000` | Legacy settings and Wi-Fi, never write from the Mac |
| `otadata` | data/ota | `0xd000` | `0x2000` | `0xf000` | Boot selection, separate approval |
| `phy_init` | data/phy | `0xf000` | `0x1000` | `0x10000` | Never write |
| `ota_0` | app | `0x20000` | `0x400000` | `0x420000` | 2.6.40 since 12-23, expected running |
| `ota_1` | app | `0x420000` | `0x400000` | `0x820000` | 2.6.38, expected inactive. The first Mikrobi trial overwrites it |
| `model` | data/`0x82` | `0x820000` | `0x100000` | `0x920000` | Vendor wake model, never write |
| `assets` | data/`0x82` | `0x920000` | `0x6e0000` | `0x1000000` | Shared legacy pack, frozen |

**Check (F).** Each partition starts where the previous one ends, except `0x10000`–`0x20000`. That 64 KiB is unassigned because apps align to 64 KiB. There is no overlap, both apps are aligned, and the end is exactly 16 MiB. 2.6.40 leaves 449,648 bytes free in its slot.

## Bootloader and rollback

| Statement | Mark | Source and date |
|---|---|---|
| The vendor bootloader (IDF 5.5.2) was never replaced | F, record | `D/OTA.md`, 12-21 |
| Its load sizes are equal in the stock log and in our 2.6.0 log, and differ from the bootloader that our build makes | F | `D/bootlog-*.txt`, 12-17, and `F/build-host/bootloader` |
| It supports new → pending → valid, or aborted after an unconfirmed reset | F, record | Disassembly of the dump of 12-17, noted in `D/OTA.md`, 12-21 |
| SHA-256 of its range `0x0`–`0x8000` in that dump: `cdd07d2dc55f16e84734e28c5b6d316a758f6938a18c9c0a3a5e6041fea055db` | F | Computed by FW-045 on 12-23. Only this range of the dump was read |
| It has returned this robot to the previous slot after a failed boot | U | The forced-failure test is still "ready" in `D/team/WORK.md` |
| A confirms itself only with audio, display, an address from Wi-Fi within 120 s and 60 s of stable run | F | `main/ota_health.cc` in `K/2.6.40/source.tgz`, equal to the one on the legacy branch `feat/mikrobi-ota` |

### A rejects itself after an ordinary boot selection

This follows from the code (F) and was not tried on the robot (I).

1. `T/fw/otadata.py make` and `esp_ota_set_boot_partition()` both write the state `NEW`. The bootloader turns it into pending.
2. A pending A looks for its own `Selected` update record in NVS (`BeginTrial`). Only A's updater writes that record. The one exception is for 2.6.36 on a robot that never enrolled.
3. Without the record, A tries to mark itself invalid and restart. This works only if the second `otadata` entry is usable (good CRC, not invalid or aborted) and the image in its slot verifies.

| Second entry when `make` selects A | Result |
|---|---|
| Mikrobi, `VALID` | Back to Mikrobi |
| A's own older entry, `VALID`, because Mikrobi's entry was aborted and `make` replaced it | One extra restart, then A starts as `VALID` |
| Not usable | No restart. A runs unconfirmed with its updates off, and the next reset marks its entry aborted |

Never use `make` for A. A must come back with the state `VALID`. `python -m tools.flash select legacy` writes that state for either slot, see [layout](layout.md).

## Archive for a full return

SHA-256 and image checks were computed on 12-23. Checksum and appended hash are valid in each app.

| Part | Archived | Size | SHA-256 or gap |
|---|---|---|---|
| **2.6.40, the current legacy release** | **Yes**, `K/2.6.40/2.6.40.bin`, with source, map and table. Unsigned, for the cable only | 3,744,656 | `16c249587c6b1b1efd11a026a925aea862909376847f4d29059f55d7fa9617ff` |
| 2.6.38, in the other slot | Yes, `R/2.6.38/app.bin`, signed | 3,736,160 | `7e35d008d487ac47358c4e40490543a76139c7187254dfdd5c1a47534a11b5b6` |
| 2.6.36, no longer installed | Yes, `R/2.6.36/app.bin` | 3,738,992 | `a36b16ceba70b913598b19cdc2041b14dfbe3e103743f77e2fc281541bd601e5` |
| r35b, before OTA | Yes, `K/r35b.bin` | 3,666,352 | `a8990b1ff37b9a3b057b14ccb4bebc232d44c64b6e7d167ad511213cb23d2b83` |
| Stock 1.0.6 (IDF v5.5.2), dispensable | Yes, `backups/app0-stock-1.0.6.bin`, a padded slot | 4,194,304 | `4b54f2a9b00223b292118ba1d594069c1ce2d8a244c4a616b0887f6b48899f57` |
| Assets | `K/r11-assets.bin`, the last recorded write (12-19) | 1,373,049 | `e305030835f99a2359779094970f185e888731653a6db381f3ef1b57b0157f27`. Whether it is installed is unknown, row 8 |
| Assets built with 2.6.38 | **Not archived.** Only `F/build-host/generated_assets.bin`, which the next build overwrites | 1,373,049 | `0bdc1fd5f547faf124b0bb34484f83193d9b507c2f345418a461912cf8f679b7` |
| Bootloader, table, vendor model | Only inside the owner's private full dumps of 12-17 and 12-21 | – | No separate artifact. FW-045 read only the bootloader range of the first one |
| `otadata` | Yes, in the owner's private partial backup of 12-23 | 8,192 | From before 2.6.40, so it selects 2.6.38 in `ota_1`. Not opened here |
| Full dump of 2.6.40 | **Missing** | – | There is only the partial backup, see row 15 |
| Exact source of 2.6.40 | Yes, `K/2.6.40/source.tgz` | 6,284,529 | A rebuild gives another hash, so return with the archived binary |
| Copy outside the Mac | **Unknown** | – | Git ignores `R` and `*.bin` |

## Return to A over the cable

Only the owner may start this, with approval for each write. Placeholders are in angle brackets. Start with `--before default-reset --after no-reset`, then pass `--before no-reset --after no-reset` to each further `esptool` step (`D/NOTES.md`). The port can vanish when the robot is switched off. Never erase the chip, never write NVS, PHY, bootloader, table, model or assets, and never touch eFuses.

**Before the first Mikrobi write**

1. Agree on the operator, power, cable, stop time and add-on revision. Turn off legacy update offers, because an offer would overwrite the inactive slot.
2. Complete rows 1–7 below. Record `<A_SLOT>`, its `<A_OFFSET>` and the other slot.
3. After the decision in row 15, the owner makes a **private** full-flash backup of the present state, or at least of NVS. A can erase all of NVS (row 12), and nothing else brings the settings back. The backup never goes into a repository, a report or a tool. A full read takes about 30 min. Restoring NVS from it is a last resort with its own approval.
4. The commands and their checks are in [layout](layout.md).

**Case 1, A is still in its slot** (every early trial). Prefer the bootloader: a Mikrobi app that is still pending rejects itself, or resets without confirming. This way is unproven until B2. Otherwise run `select legacy`.

**Case 2, A is in no slot.** Run `write legacy`, then `select legacy`. A may go into either slot, because `select legacy` finds it and selects it as `VALID`. So neither the overwriting of an active, working Mikrobi app (the former case 2b) nor a further tool (2c) is needed. Untried on the robot.

**After the first trial 2.6.38 is gone from `ota_1`** and exists only in the archive. The private `otadata` copy from before 2.6.40 must then not be restored: it selects `ota_1`.

**After each case**

1. Start the app with `esptool --before no-reset --after watchdog-reset ... chip-id`. The notes say that a normal reset can leave the chip in download mode.
2. Run `ota status` on the filtered console. Expect `running=2.6.40`, the agreed slot and `VALID`.
3. Start the matching add-on if it was stopped. Check Wi-Fi, wake word, one spoken turn and that the settings are still there. The limit is 30 min from the decision, see the [full legacy rollback](../../../mikrobi-server/docs/MIGRATION.md#full-legacy-rollback).

## Unknowns and contradictions

The checks read only. `esptool` still resets the robot, so each one needs the owner's window. `verify-flash` compares on the chip and exports nothing.

| # | Unknown or drift | Exact check for FW-045 | Blocks writes |
|---|---|---|---|
| 1 | Running version and slot. Only the record of 12-23 names 2.6.40 in `ota_0`. `D/HANDOFF.md`, `D/OTA.md`, MIGRATION and the notes of 12-22 are older | `inspect` with the archived app, then `ota status`. Any other version stops the session and reopens this page | Yes |
| 2 | Content of the inactive slot, 2.6.38 by the record | `inspect` with the backup | Yes |
| 3 | State of both `otadata` entries | `inspect`. The entry of A must have a good CRC and be `VALID` | Yes |
| 4 | Installed partition table | `inspect` compares all seven rows and the MD5 entry with the layout above | Yes |
| 5 | Installed bootloader | `inspect` compares the SHA-256 of `0x0`–`0x8000` with the one above. Equality carries the rollback analysis over to this robot | Yes |
| 6 | Rollback was never seen working on this robot | No read-only check can prove it. The owner accepts the analysis plus the cable return for B1, or runs the legacy forced-failure test first. B2 proves the Mikrobi fallback | Yes, until decided |
| 7 | A must not be selected with `NEW` | Done on a fake robot by FW-045 for both slot orders: `select legacy` writes only `VALID` | No |
| 8 | Installed assets. r11 is the last recorded pack, later writes are not excluded | `verify-flash 0x920000` with `r11-assets.bin`, then with the packs of 2.6.38 and 2.6.40 if they are archived. Record which one matches | No for an app-only write, yes for any assets write |
| 9 | Source of A. 2.6.38 had no exact commit. 2.6.40 has its source archived | None on the device | No |
| 10 | Hash of A. The tool pins the app hash of this page | `inspect` with the archived app | No |
| 11 | Free space, 449,648 bytes | Bounds check against `0x400000` | No |
| 12 | Free NVS space. A erases all of NVS when it finds no free page or a newer format (`main/main.cc`) | Entry counts only, through an approved on-device reader. Never dump it | No for a probe without NVS writes, yes for any persistent write |
| 13 | Server revision. `device.md` says `14f119ed`, the server's `docs/bench/reference.md` says `b85b076f`, the later note says `ec7a1a35`. A newer deploy is prepared | The operator reads `FORK_REF` in the running add-on on the day (PR-003) | No for the write, yes for calling the pair matched |
| 14 | eFuse state since 12-17 | `espefuse summary`, compare only the protection fields. Do not store the output | Yes if secure boot or encryption is on |
| 15 | No full backup of the present state. By the record there is a private copy of the first 128 KB, which includes NVS and `otadata`, from before 2.6.40, and the rest was compared on the chip with archived files. The rules also conflict: the workspace `AGENTS.md` says to back up before writing flash, [MIGRATION](../../../mikrobi-server/docs/MIGRATION.md#flash-gate) says never to dump flash | The owner decides whether the partial backup is enough. Until then the tool demands a full one | Yes |

## Open for the owner

- [ ] Confirm that A is 2.6.40 and that this page matches the robot.
- [ ] Confirm a copy of `K/2.6.40`, `R/2.6.38` and the backups outside the Mac.
- [ ] Decide row 15: make a private full backup before the first write, or accept the partial one of 12-23.
- [ ] Archive `generated_assets.bin` of 2.6.38 before the next legacy build.
- [ ] Decide row 6, and whether the legacy tests run before B1. They change A.
