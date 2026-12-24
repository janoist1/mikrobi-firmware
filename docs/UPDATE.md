# Updates over the air

The wire contract is `services-v1.0`, unchanged: [device services](../../mikrobi-server/docs/PROTOCOL.md#device-services), [R1 to R4](../../mikrobi-server/contracts/services/lifecycle.md#app-release), the [HTTPS checks](../../mikrobi-server/contracts/services/README.md#https) and the limits in `routes.json`. This page only adds what they leave open.

## Server and robot

1. **Offer.** The robot asks `GET /mikrobi/v1/release` with its own bearer, when nobody talks with it. 204 means there is nothing for it. A withdrawn offer is a 204 too. The robot decides when to ask, so an offer is never urgent.
2. **Fetch.** `GET /mikrobi/v1/artifacts/{id}`, always from byte zero. Both answers need `Content-Length` and the content type of `routes.json`. The robot refuses redirects, chunked bodies, compression and a length that differs from `size`.
3. **Manifest values of this firmware**, all compared exactly: `board` `t25s`, `layout` `t25s-dual-4m`, `bootloader` `rollback`, `app` `mikrobi-1`, `pack` `none`, `store` `settings-v2`. One selection keeps one digest: a change needs a new selection.
4. **Report.** `hello.build` names the running version. SV-043 owns the field of `status` for the rest. Proposed: `update` with `selection`, `phase`, `attempts`, `outcome` and `refused`. There is no progress message in v1, and the robot shows the progress on its screen.

`refused` is one of: `records_off`, `records_failed`, `unconfirmed`, `conversation`, `power`, `memory`, `server`, `manifest`, `incompatible`, `changed`, `legacy`, `transfer`, `image`, `digest`, `flash`. Only `transfer`, `image`, `digest` and `flash` spend one of the three downloads of a selection. A person who starts to talk stops a download without spending one.

## On the robot

- **Written:** the inactive slot and `otadata`, through the SDK, and own records in the namespace `mikrobi`. While `net::keep_settings` is off there is no record, so every update is refused with `records_off`.
- **Legacy image:** a slot with an app that is not Mikrobi is never overwritten. The exception is a permission record on that one robot. Nothing writes that record yet.
- **Trial.** Only the image of the stored `selected` record can confirm itself. It needs settings, screen, sound, button, wake detector, Wi-Fi driver, tasks and memory in order for two thirds of `health_us`, all within `health_us` (30 s, R4). Server and network are only logged. A crash or a power cut before that returns to the previous image and ends the selection. A person has to select again.
- **An image written over USB** has no such record. It never confirms itself, and any restart ends it. The start log names which of the two it is.

## The way back by hand

After the start the screen offers the previous version for a moment. Press the button then, hold it for 10 s and let go. This works only if the other slot holds a complete, confirmed image.

**Do not hold the button while you plug the robot in or switch it on: the chip then waits for a cable update, and the screen stays dark until you let go and switch it off and on again.**

- **No collision.** The offer comes before the robot's tasks exist, so there is no volume, wake phrase or reply that the button could change. A button that was already down does not count. The robot starts only after the button is up, so nothing of the hold reaches the talk button. The restart also waits for that, so the button is never down when the chip starts.
- **Limit.** It cannot rescue an image that dies before the offer. Before the confirmation the bootloader does that. Afterwards only the cable helps.

## What the digest protects against

The SHA-256 comes over TLS from the server that this robot trusts. It catches a damaged or truncated download, a wrong file, a fault while writing and somebody on the network. It does **not** protect against a server, release store or certificate key in the wrong hands, nor against somebody with a cable. That needs signed images, a later product step.

## State

- **Done, on the host only:** health, trial, way back and records (`components/update/health`), manifest reader (`components/wire`), HTTPS fetch and updater (`components/update/download`), with fakes for flash, records and server. Nothing of it runs in the firmware yet, and no target build has compiled it.
- **Still to do:** the ESP-IDF adapter for `Slots` and `Hash`; the wiring in `main` (reset cause, `another_image_failed`, the offer of the way back, the parts of the trial, a second TLS port for the fetch while no voice session is open, the restart); the server side SV-043 with the `status` field; the owner's decisions to turn on `keep_settings` and to write the permission record; proof of rollback, stack and memory on the target (FW-065, FW-053).
- **First next step:** write `main/update/esp_update.{hpp,cpp}` over `esp_ota_*`, `esp_partition_read` and `psa_hash_*`, and compile it in a hosted target build.
