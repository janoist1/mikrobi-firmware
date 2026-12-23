# T25S installed state A and the way back

FW-001, offline review of 2026-12-23. No device was read. Paths use the [legacy prefixes](../TASKS.md#legacy-path-legend). `R` is `releases/` and `K` is `firmware/builds/` in the legacy workspace. All dates are 2026.

**F** is a fact, read from the named file or from a dated record. **I** is an inference. **U** is unknown. A fact about the device is only as fresh as its date, so FW-045 confirms every one before a write.

**First write: blocked.** Rows 1–7 under [Unknowns](#unknowns-and-contradictions) and the owner's confirmation of this page are open.

## Identity of A

| Item | Value | Mark | Source and date |
|---|---|---|---|
| Release | `2.6.38`, project `xiaozhi`, board `ai-chatbot-t25s` | F | `R/2.6.38` manifest and app description, built 12-21 18:38 |
| Installed | 2.6.38 since 12-22 14:53, health not rechecked by the author | F, record | `D/team/areas/device.md`, 12-22 |
| Slots | Runs from `ota_1`, 2.6.36 in `ota_0` | F, record | `D/team/areas/device-bench.md`, 12-22, "partly from memory" |
| Slot history | r35b in `ota_1`, then 2.6.36 into `ota_0`. 2.6.37 skipped. 2.6.38 replaced r35b | F to 2.6.36, then I | `D/NOTES.md`, 12-21 18:21, and the two rows above |
| SDK | ESP-IDF v6.0.2 | F | App description of 2.6.38 |
| Chip | ESP32-S3 rev v0.2 | F | `D/bootlog-ours-2.6.0.txt`, 12-17 |
| Memory | 16 MB quad flash, 8 MB octal PSRAM at 80 MHz | F | `D/NOTES.md` and the same boot log, 12-17 |
| Protection | Secure boot off, flash encryption off, download mode open | F | `D/NOTES.md`, eFuse read of 12-17 |
| Wake models | Two microWakeWord models inside the app | F | `F/build-host` of 2.6.38, 12-21 |
| Server side | Legacy add-on config `0.1.3`, server fork `ec7a1a35`, deployed 12-22 16:48 | F, record | `H/ha-addons/ai_robot_server`, `D/NOTES.md` |

## Layout

`B/partitions.csv` equals the table built with 2.6.38 (`F/build-host/partition_table`, 12-21). Its header says it was copied from the stock flash. OTA does not write the table, so the same table on the device is an inference.

| Partition | Type | Offset | Size | End | Role |
|---|---|---|---|---|---|
| (bootloader) | – | `0x0` | up to `0x8000` | `0x8000` | Vendor bootloader, never write |
| (table) | – | `0x8000` | `0x1000` | `0x9000` | Never write |
| `nvs` | data/nvs | `0x9000` | `0x4000` | `0xd000` | Legacy settings and Wi-Fi, never write from the Mac |
| `otadata` | data/ota | `0xd000` | `0x2000` | `0xf000` | Boot selection, separate approval |
| `phy_init` | data/phy | `0xf000` | `0x1000` | `0x10000` | Never write |
| `ota_0` | app | `0x20000` | `0x400000` | `0x420000` | 2.6.36 on 12-22, expected inactive |
| `ota_1` | app | `0x420000` | `0x400000` | `0x820000` | 2.6.38 on 12-22, expected running |
| `model` | data/`0x82` | `0x820000` | `0x100000` | `0x920000` | Vendor wake model, never write |
| `assets` | data/`0x82` | `0x920000` | `0x6e0000` | `0x1000000` | Shared legacy pack, frozen |

**Check (F).** Each partition starts where the previous one ends, except `0x10000`–`0x20000`. That 64 KiB is unassigned because apps align to 64 KiB. There is no overlap, both apps are aligned, and the end is exactly 16 MiB. 2.6.38 leaves 458,144 bytes free in its slot.

## Bootloader and rollback

| Statement | Mark | Source and date |
|---|---|---|
| The vendor bootloader (IDF 5.5.2) was never replaced | F, record | `D/OTA.md`, 12-21 |
| Its load sizes are equal in the stock log and in our 2.6.0 log, and differ from the bootloader that our build makes | F | `D/bootlog-*.txt`, 12-17, and `F/build-host/bootloader` |
| It supports new → pending → valid, or aborted after an unconfirmed reset | F, record | Disassembly noted in `D/OTA.md`, 12-21 |
| It has returned this robot to the previous slot after a failed boot | U | The forced-failure test is still "ready" in `D/team/WORK.md` |
| 2.6.38 confirms itself only with audio, display, an address from Wi-Fi within 120 s and 60 s of stable run | F | `F` branch `feat/mikrobi-ota`, `main/ota_health.cc` |

### A rejects itself after an ordinary boot selection

This follows from the code (F) and was not tried on the robot (I).

1. `T/fw/otadata.py make` and `esp_ota_set_boot_partition()` both write the state `NEW`. The bootloader turns it into pending.
2. A pending 2.6.38 looks for its own `Selected` update record in NVS (`BeginTrial`). Only A's updater writes that record. The one exception is for 2.6.36 on a robot that never enrolled.
3. Without the record, A marks itself invalid and starts the other slot.

So a return with the existing tool, or a selection by a Mikrobi app, would boot straight back into Mikrobi. A must come back with the state `VALID`. The return below restores the saved `otadata`, in which A is already valid. No tool can write a new `VALID` entry yet.

## Archive for a full return

SHA-256 and image checks were computed on 12-23. Checksum and appended hash are valid in each app.

| Part | Archived | Size | SHA-256 or gap |
|---|---|---|---|
| **2.6.38, the current legacy release** | **Yes**, `R/2.6.38/app.bin`. The same bytes are in its signed `release.tar` and in `K/2.6.38.bin` | 3,736,160 | `7e35d008d487ac47358c4e40490543a76139c7187254dfdd5c1a47534a11b5b6` |
| 2.6.36, in the other slot | Yes, `R/2.6.36/app.bin` | 3,738,992 | `a36b16ceba70b913598b19cdc2041b14dfbe3e103743f77e2fc281541bd601e5` |
| r35b, before OTA | Yes, `K/r35b.bin` | 3,666,352 | `a8990b1ff37b9a3b057b14ccb4bebc232d44c64b6e7d167ad511213cb23d2b83` |
| Stock 1.0.6 (IDF v5.5.2), dispensable | Yes, `backups/app0-stock-1.0.6.bin`, a padded slot | 4,194,304 | `4b54f2a9b00223b292118ba1d594069c1ce2d8a244c4a616b0887f6b48899f57` |
| Assets | `K/r11-assets.bin`, the last recorded write (12-19) | 1,373,049 | `e305030835f99a2359779094970f185e888731653a6db381f3ef1b57b0157f27`. The pack built with 2.6.38 has the same size but another hash |
| Bootloader, table, vendor model | Only inside the owner's private full dumps of 12-17 and 12-21 | – | No separate artifact. Not opened here |
| `otadata` of A | **Missing** | 8,192 | The only copy predates our firmware. Save it before the first write |
| Full dump of 2.6.38 | **Missing** | – | The newest dump holds r35b |
| Exact source of 2.6.38 | **Missing** as a commit | – | See row 9 |
| Copy outside the Mac | **Unknown** | – | Git ignores `R` and `*.bin` |

## Return to A over the cable

Only the owner may start this, with approval for each write. Placeholders are in angle brackets. Pass `--before default-reset --after no-reset` to each `esptool` step, so that nothing boots halfway. Never erase the chip, never write NVS, PHY, bootloader, table, model or assets, and never touch eFuses.

**Before the first Mikrobi write**

1. Agree on the operator, power, cable, stop time and add-on revision. Turn off legacy update offers, because an offer would overwrite the inactive slot.
2. Complete rows 1–7 below. Record `<A_SLOT>`, `<A_OFFSET>` and the inactive `<B_OFFSET>`.
3. Save `otadata` to the owner's private store and require `ota_<A_SLOT>`, state `VALID`: `esptool --chip esp32s3 -p <PORT> read-flash 0xd000 0x2000 <A_OTADATA>`, then `T/fw/otadata.py show <A_OTADATA>`.

**Case 1, A is still in its slot** (every early trial)

1. Prefer the bootloader. A Mikrobi app that is still pending rejects itself, or resets without confirming. This way is unproven until B2.
2. Otherwise verify that A is intact: `esptool ... verify-flash <A_OFFSET> <A_APP>`.
3. With approval for boot selection, restore the saved bytes: `esptool ... write-flash 0xd000 <A_OTADATA>`, then verify them.

**Case 2, both slots held Mikrobi**

1. Check `<A_APP>` against the hash above. Its size must be at most `0x400000`.
2. Write the inactive slot only: `esptool ... write-flash <INACTIVE_OFFSET> <A_APP>`, then verify it.
3. Select it with a reviewed `otadata` entry in the state `VALID`. **This tool does not exist, so case 2 is not possible today.** Do not use `otadata.py make`.

**After both**

1. Start the app with `esptool --before no-reset --after watchdog-reset ... chip-id`. The notes say that a normal reset can leave the chip in download mode.
2. Run `ota status` on the filtered console. Expect `running=2.6.38`, the agreed slot and `VALID`.
3. Start the matching add-on if it was stopped. Check Wi-Fi, wake word, one spoken turn and that the settings are still there. The limit is 30 min from the decision, see the [full legacy rollback](../../../mikrobi-server/docs/MIGRATION.md#full-legacy-rollback).

## Unknowns and contradictions

The checks read only. `esptool` still resets the robot, so each one needs the owner's window. `verify-flash` compares on the chip and exports nothing.

| # | Unknown or drift | Exact check for FW-045 | Blocks writes |
|---|---|---|---|
| 1 | Running version and slot. `D/HANDOFF.md` (12-18 to 12-20) and MIGRATION name `ota_1` for the fork and stock in `ota_0`. `D/OTA.md` calls OTA "not yet live". Records of 12-21 and 12-22 replace all three, but tests of 2.6.39 and of going back are planned | `ota status`, then `verify-flash` of 2.6.38 at the running offset. Any other version stops the session and reopens this page | Yes |
| 2 | Content of the inactive slot | `verify-flash` of 2.6.36 at the inactive offset. A mismatch means that the slot is unknown | Yes |
| 3 | State of both `otadata` entries | `read-flash 0xd000 0x2000`, `otadata.py show`. The entry of A must have a good CRC and be `VALID` | Yes |
| 4 | Installed partition table | `read-flash 0x8000 0x1000`, decode it and compare all seven rows and the MD5 entry with the layout above | Yes |
| 5 | Installed bootloader | `read-flash 0x0 0x8000`, compare privately with the same range of the 12-17 dump. Equality carries the rollback analysis over to this robot | Yes |
| 6 | Rollback was never seen working on this robot | No read-only check can prove it. The owner accepts the analysis plus the cable return for B1, or runs the legacy forced-failure test first. B2 proves the Mikrobi fallback | Yes, until decided |
| 7 | A rejects a `NEW` selection, and no tool writes `VALID` | Dry run on synthetic `otadata` for both slot orders. Refuse `NEW` for A, and refuse a session without the saved bytes of row 3 | Yes. Case 2 also needs the writer before the second slot is used |
| 8 | Installed assets. r11 is the last recorded pack, later writes are not excluded | `verify-flash 0x920000` with `r11-assets.bin`, then with the pack of 2.6.38. Record which one matches | No for an app-only write, yes for any assets write |
| 9 | Source of 2.6.38. `device.md` names commit `b97bc0e2`. The build tree differs from it in five files, and the binary holds a text that only the tree has. The commit also turns noise suppression on, which breaks the wake word. The branch is not on the fork's remote | None on the device. Return with the archived binary, never with a rebuild from that commit | No |
| 10 | Hash of 2.6.38. `device.md` gives `570d52b1…`, which is the `release.tar`, not the app | Pin the app hash from this page | No |
| 11 | Free space. Notes say about 300 KB, the files give 458,144 bytes | Bounds check against `0x400000` | No |
| 12 | Free NVS space. A erases all of NVS when it finds no free page or a newer format (`main/main.cc`) | Entry counts only, through an approved on-device reader. Never dump it | No for a probe without NVS writes, yes for any persistent write |
| 13 | Server revision. `device.md` says `14f119ed`, the server's `docs/bench/reference.md` says `b85b076f`, the later note says `ec7a1a35`. A newer deploy is prepared | The operator reads `FORK_REF` in the running add-on on the day (PR-003) | No for the write, yes for calling the pair matched |
| 14 | eFuse state since 12-17 | `espefuse summary`, compare only the protection fields. Do not store the output | Yes if secure boot or encryption is on |

## Open for the owner

- [ ] Confirm that A is 2.6.38 and that this page matches the robot.
- [ ] Confirm a copy of `R/2.6.38`, `R/2.6.36` and the full dump outside the Mac.
- [ ] Decide row 6, and whether the legacy tests run before B1. They change A.
- [ ] Decide whether the exact source tree of 2.6.38 is committed before it changes.
