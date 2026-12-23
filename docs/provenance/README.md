# Firmware provenance and distribution

[The FW-003 ledger](firmware.toml) records the material inspected, its disposition and its consuming tasks. `host_use` covers the native sim and its tooling. `target_use` covers the ESP32-S3 T25S build. `commercial_distribution` covers distributing the scoped material with a product, sim or tool. `allowed` records permission under the listed terms. `hold` requires the recorded verification or approval. `forbidden` records a license or project exclusion. `not_applicable` applies only to a platform outside the candidate's scope. `verified` describes the scoped terms. `legacy:` references resolve under the read-only legacy workspace. `archive:` references name a file inside the hashed release archive.

## Engineering decisions

- Rewrite the application, session, queue, startup and settings logic. Review per-file terms under the legacy MIT grant. Use the Apache-licensed JD9853 driver and ES8388 component as candidates. Hold recovered initialization and local board code with unverified grants. The board-tree quirc snapshot remains held until FW-031 pins an upstream ISC release or clears the local changes.
- Use one portable libopus pin and review the referenced patent grants before sale. Keep ESP-SR and the other Espressif-restricted components off the host. The embedded WebRTC NS mode remains held pending confirmation of its attribution and grants. The pinned ESP-IDF Wi-Fi, PHY and BLE archives declare Apache-2.0, and Mikrobi confines the ESP32-S3 binaries to the T25S. Hold the aggregate SDK pending the FW-004 and FW-066 linked-component inventory.
- Use SDL3 3.4.22 for the host window and audio. Vendor its headers for compilation and lint, and link its library dynamically only in the optional interactive build. Headless tests use WAV and pixel sinks.
- FW-017 owns one portable RFC 6455 client over the HAL network port for both builds. Drop libwebsockets. FW-061 uses system dynamic socket linkage and qualifies vendored Mbed TLS 3.6.8 LTS, selecting Apache-2.0 from its dual grant. Set `host_use` to `allowed` after inspecting notices for the vendored source and enabled modules. Host SDK headers and system libraries are excluded from redistribution. The T25S uses ESP-IDF sockets and the SDK's Mbed TLS. cJSON remains the candidate for FW-018 subject to its wire bounds and allocation limits.
- Keep injected wake events in native tests while standalone TFLM and the model inputs are on hold. The Espressif TFLM, esp-nn and esp-dsp pins are target candidates. Generate fresh test WAVs, tones and procedural UI. Use original bitmap glyphs or an individually cleared font.
- Reconcile the ledger with the active host vendors and the uv and CPython pins. FW-049 owns cppcheck and compiler/SDK policy in [host.toml](../quality/host.toml) and the locked wheel and notice inventory in [dependencies.toml](../quality/dependencies.toml). The existing host gates validate those sources. Inspect artifact-level notices before redistributing bootstrap binaries.

## Owner decisions

The owner approved ports of MIT-licensed fork code on 2026-12-21, with the notice retained and each file reviewed first.

On 2026-12-22, the [31 pending `use` records](../evidence/FW-003.md#w1-owner-decision) including SDL3 and its host audio API were approved by the owner. The ledger marks them `owner-approved` for their listed platforms only. All notice duties and commercial distribution decisions remain unchanged.

On 2026-12-23 the owner allowed the pin mapping and the other hardware facts of the T25S in this public repository, as `t25s-board-facts`. Its verified terms are this decision and its scope. No vendor grant was seen or claimed. The vendor code and the initialization table of the display stay on hold, and so does the commercial decision.

Also on 2026-12-23 the owner allowed the port of the Apache-2.0 `jd9853-driver` in this public repository, with its attribution and license text. This covers the code and not a flash: the panel voltages, timing and gamma in it belong to another glass and need a decision of their own before the first write to a robot.

Wake models and manifests, extracted art, fonts, media and other items with unclear rights stay on hold. Espressif-only libraries stay forbidden on the host. These decisions remain due:

1. Provide a per-file author and grant record for the eyes, earcon code, local ES8388 setup, bag, QR and scheduler sources. Identify any imported code. For recovered initialization, obtain the vendor terms or approve an independent implementation from verified hardware facts and published documentation.
2. Provide both model exports' sanitized training inventories. Verify the three Piper voice cards, the exact Edge or other provider terms, and each actual negative and augmentation source. Document permission for the training inputs, generated audio, model weights and manifests for household use and for commercial distribution. Approve retraining with cleared inputs for any unresolved model.
3. Inventory the selected earcons, offline voice clips and generated fonts by digest and establish who can authorize each output. Confirm embedded playback and product redistribution rights for any provider-generated prompt. Approve original replacements where terms remain unresolved.
4. Approve the exact vendor and media inventory with the notice package before shipment. Confirm the Espressif product scope for any restricted binary selected for sale and retain its full license. Review the libopus patent grants and artifact-level dependency notices.

An allowed household use is limited to the approved material and platform. Household operation grants no permission to share assets in CI or to sell firmware-bearing devices. The planned commercial release includes manufactured robots, bundled firmware, offline assets and distributed update images. It requires the commercial decision for each shipped dependency, model and asset. Unresolved local materials remain on hold for household pilot images as well. Owner-held private voice sources are excluded from project builds and shared CI.
