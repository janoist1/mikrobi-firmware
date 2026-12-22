# FW-049 host gate proof

## Reservation and environment

FW-049 was pulled forward from FW-058, FW-050 and PR-005 by owner request. The final fix pass reserves `tools/ci.sh`, `tools/gates/`, `host/CMakeLists.txt`, the locked Python tools, gate tests and quality documentation. Base `961e840`, paired server base `a4aaca0`, proposed wire revision `v1.0-draft3`. The smoke namespace declares no wire or HAL contract.

The macOS reference is arm64 with Apple Clang 15.0.0, macOS SDK 14.5, CPython 3.12.12, uv 0.9.13, CMake 3.31.6, the Ninja 1.11.1.4 wheel, LLVM lint wheels 21.1.0 and local cppcheck 2.23.0. The host policy also records the hosted compiler families and SDK. The vendored doctest 2.4.12 files include their MIT license. This replaces the Boost, cmeel and NumPy wheels. The CMake wheel adds BSD, Apache and bundled component notices, and Ninja adds an Apache notice. The manifest preserves the LLVM wheel notices and cppcheck archive and source-notice requirements. Keep applicable notices and terms with redistribution. [Host policy](host.toml) · [Wheel approvals](dependencies.toml) · [Quality limits](../QUALITY.md#running-and-maintaining-the-host-gate)

## Deliberate-break replay

The first review mutations ran in an isolated repository-local copy with synthetic inputs. Each failed on the recorded check. Where the assertion or sanitizer was the intended detector, the mutated program built successfully first. Commands below use `py` for `.venv/bin/python`, `source` for `py tools/gates/source.py` and `DB` for the relevant preset's `compile_commands.json`.

| Gate | Command | Mutation and observed result |
|---|---|---|
| FW-018 fixture inventory | `test_contract_digests` and `wire::all frozen v1 outcomes in both directions` | Refreshed the exact FW-050 lock checksum for the two missing PR-005 files. The digest check still requires the complete inventory and each file hash. Replay requires the count of every file. |
| Wheel approvals and lock | `py tools/gates/dependencies.py`, `uv lock --check` | Change the clang-format pin, remove its direct requirement or declare an incorrect SPDX value. Each exited 1. |
| Notices and dependency acquisition | `py tools/gates/dependencies.py --installed`, gate regression suite | An absent distribution-level notice exited 1. The regressions also reject an empty installation, wrong artifact digest, an unrelated suffix-matching notice, a blank notice, undeclared CMake FetchContent and an invalid Clang identity. |
| FW-059 and FW-060 optional SDL | `test_only_pinned_opt_in_host_sdl_lookup_is_approved` | The old desktop exception accepted forced activation and directory redirection. Only the exact default-off block in `host/CMakeLists.txt` passes with the 3.4.22 policy and both registered headers. Missing headers, wrong paths or pins, unconditional or repeated lookup, extra packages, option overrides, SDL directory or root assignments and CMake prefix redirects via `set` or `list` fail. |
| Inventory and size | `source format` | An unknown `src/` translation unit failed classification. A 601-line tooling TU, root CMake file, `.inl`, `.inc` and uppercase `.C` each exited 1 on size. CR-only source also exited 1. The ignore regression checks that synthetic NVS, nested data and local test sources are visible to Git. |
| Portable manifest and compile coverage | `source format`, `source compile DB host-debug` | A nonexistent portable manifest entry, deleted test TU and extra platform TU each exited 1. Missing and duplicate compile records have permanent regressions. |
| Portable headers | `source format`, gate regression suite | FreeRTOS, comment delimiters inside strings, the `%:include` digraph, `include_next` and an inactive forbidden include each exited 1. A separate Clang dependency probe resolved an apparent standard include to an unapproved shadow header. The dependency verifier rejected it. A regression also checks that a transitive component cannot be included directly without a declared edge. |
| Compiler and suppression controls | `source format`, `source compile DB host-debug`, CMake debug build | The nested tidy config, `clang-format off`, injected `-w`, missing UBSan flag, an unused local and portable `throw` all failed. Regressions also cover `-Wno-error`, RTTI overrides and a missing final sanitizer link flag. |
| Format and static analysis | `source format`, `source compile DB host-release`, the cppcheck gate | Bad formatting, an unbraced release-only conditional, redundant initialization and a fake cppcheck version all exited 1 with their respective diagnostics. |
| Local clang-tidy cache | `test_tidy_cache` with `MIKROBI_TIDY_CACHE` set | After a remembered pass, a defect with identical preprocessed text, one only in an included header and one only in a branch the analyzer takes each failed. A changed flag, comment or analyzer ran again. Computed includes and CI environments were never cached. A preprocessed-text key had hidden the first and third defect. |
| Test inventory and assertion | `py tools/gates/host_tests.py host-release`, release CTest | Removing doctest registration exited 1 with missing tests. Inverting the assertion produced a CTest exit 8 in release. Disabled and skipped inventories are covered by permanent regressions. |
| Sanitizer behavior | CTest with `-R '^positive values are admitted$'` | The ASan heap overflow, UBSan signed overflow and TSan race produced their respective sanitizer diagnostics and exited 8. |
| Map accounting and ceilings | `py -m unittest discover -s tests/quality`, `py tools/gates/map_budget.py` | Double-counting physical aliases failed the unit test. Reducing the internal, DRAM and IRAM limits by one byte failed each budget. A nondotted 128-byte DRAM section raised usage to 160 B and failed. A truncated map failed on the missing completion marker. Unknown regions and records, invented larger ceilings, incorrect baseline digest and map/ELF mismatch have permanent failures. |
| Staged snapshot | `python3.12 -I tools/gates/check_index.py` in a scratch Git repository | Stage a file and leave a newer version unstaged. The check exited 1 before the working-tree fast gate. |

## Second fix pass replay

The 15 permanent regressions run through `.venv/bin/python tools/gates/regressions.py`. The W0 replay used a scratch copy of the working tree and temporary synthetic inputs. It exercised five translation units and four cases in two binaries in each preset.

| Finding | Negative check and control |
|---|---|
| H1 | An undeclared direct component edge, a shadow standard header and a malformed vendor task ID failed. The W0 replay passed with host C++ and headers, a `host/cmake/` helper, a header-only HAL, a mixed C and C++ component, `-I components`, C and C++ standard headers, a second executable and a vendor approval referring to FW-003. The acquisition regression rejects active FetchContent and accepts its mention in a CMake line comment. |
| H2 | A file containing `16'000` and a comment apostrophe still rejected an inactive `<unistd.h>` and a split diagnostic pragma. The same constant and a fake FreeRTOS include in a block comment passed. A continued legitimate include passed. |
| M1 | A `macos:LICENSE` notice key failed validation before filtering by platform. |
| M2 | Appending `NOLINT(*) clang-format off` to an approved `NOLINTNEXTLINE` line failed. The one reviewed token passed. |
| M3 | `LC_ALL=C SDKROOT=/nonexistent TSAN_OPTIONS=halt_on_error=bad tools/ci.sh` passed using SDK 14.5 and working TSan. The invalid SDK failed direct `xcrun --show-sdk-version` resolution outside the gate. |
| M4 | Missing C11, a GNU C++17 override and `--system-header-prefix` each failed. The synthetic C header compiled under the gate and failed when forced through C++. A non-system vendor header with a tidy finding passed under the configured filter and failed when the wildcard override was reintroduced. |
| Apple Clang and cppcheck | An unapproved SDK and a compiler exception missing its reviewer failed. A same-family patch build and a reviewed exact compiler/SDK exception passed. An unreviewed cppcheck entry failed and its exact matching task-linked approval passed. |
| CTest and map | The second binary's comma-containing case passed with doctest's escaped selector. A changed selector failed. Removing sanitizer link options failed the debug link with unresolved ASan symbols. A GNU ld `/DISCARD/` pseudo-section preserved the byte totals and a nonzero allocation on that record failed. |
| Workflow and evidence | The workflow's Python verifier accepted the matching digest and rejected changed archive bytes. The workflow parsed with actionlint 1.7.7 and the upload lists the six firmware evidence files explicitly. The uv wheel bootstrap installed the newly listed Linux aarch64 artifact with pip hash checking. |

## Final fix pass replay

| Finding | Negative check and control |
|---|---|
| H1 | Rejected portable angled spellings `netdb.h`, `syslog.h`, `zlib.h`, `dispatch/dispatch.h`, `os/log.h`, `SDL2/SDL.h` and `./stdint.h`. Rejected an authored shadow of `<cstdint>` and an undeclared quoted include found in a compiler root. Accepted `<cstdint>`, `<atomic>`, `<variant>`, `<stdint.h>` and a quoted header on a direct component edge. |
| M1 | Rejected `??=pragma` and inactive `??=include <unistd.h>` in C11 source and an owning C target's `.h`. Clang failed an active trigraph under `-Werror=trigraphs`. The compile audit rejected a command missing that flag. |
| M2 | Rejected single-OS notices for a cross-platform wheel and an empty Linux digest list. Accepted the single-OS notice for a macOS-only wheel. |
| M3 | Rejected `- { uses: unapproved/action@main }`, a duplicate key containing an unapproved action and a branch name present in the approval data. Accepted the full approved SHA in block and flow YAML. |
| M4 | In a scratch CMake build with two targets under `host/desktop/`, removing the header's owning target declaration or setting an unapproved `SYSTEM` path failed. The complete three-preset run passed with a second manifest-approved vendor root, a target-specific `.h` and an independent `components/demo_hal/include/demo_hal/` header pair. |
| L1 suppressions | Accepted the exact task-linked dotted clang-analyzer name and rejected a different dotted diagnostic on the same line. |
| L1 CTest | Accepted the discovered `hal::` test names with unprefixed doctest selectors and rejected a mismatched prefix or selector. Rejected an extra sanitizer runtime symbol. The release preset passed with a symlinked build directory and rejected an executable symlink that resolved outside it. |
| Hosted interpreter source | setup-python stopped on macos-15 because its manifest has no CPython 3.12.12 for macOS arm64. The workflow now takes the same version from the hash-pinned uv on both hosts. `tools/gates/bootstrap.py` still rejects any other interpreter version, and an unused setup-python approval would fail the action gate. |
| Parallel lint | Clang-tidy runs four files at a time with unchanged checks and inputs. Cppcheck stays serial, because `-j` without a build directory drops its whole-program analysis. `test_parallel_lint_finishes_every_check_and_keeps_failures` fails if a failing file is dropped, or if a failure or a missing tool skips a later file. A use after free planted in a portable source exited 1. |

`LC_ALL=C tools/ci.sh` passed on macOS arm64 with Apple Clang 15.0.0 and SDK 14.5 and in a clean Ubuntu 24.04 aarch64 Docker container with Ubuntu Clang 18.1.3. Both passed 20 gate regressions. Each ASan/UBSan, optimized release and TSan preset analyzed 2/2 authored TUs and passed 3/3 doctest cases. There were zero authored static findings and zero sanitizer reports. The first Linux run identified UBSan handler symbols in Ubuntu's static TSan runtime. A standalone Clang probe reproduced this and the final symbol check requires the exact platform-specific set. The W0 scratch replay of the same command analyzed 4/4 TUs per preset. The final synthetic map reported 48 B internal, 32 B DRAM, 32 B IRAM, 24 B flash and 8 B PSRAM. Local macOS evidence is in `build/gate-evidence/`. The gate scripts total 1,363 lines, up from 1,293.

The pass adds PyYAML 6.0.3 under MIT with its wheel notice and locked artifact inventory. The dependency preflight ran before wheel sync. The workflow check ran after installed-wheel verification. [Wheel approvals](dependencies.toml)

## Vendor digest lists, FW-061

A vendor entry may name a `digest_list`, a `sha256sum` file inside the vendor directory that is itself pinned under the entry's `files`. Mbed TLS uses it so that 130 records stay out of `host.toml`. The license notice stays pinned there directly. Vendored translation units compile in their own target with `EXPORT_COMPILE_COMMANDS OFF`, so the analyzers see authored code only. `source.py compile` therefore reads the vendor commands from the Ninja build graph and checks them against the pinned C files, the reviewed compiler and the sanitizer and `NDEBUG` flags of the preset. Hiding an authored unit the same way still fails the compile inventory as a missing source.

| Finding | Negative check and control |
|---|---|
| Digest list | `test_vendor_digest_list_is_pinned_and_covers_each_file` accepts a matching list. It rejects a list whose own digest differs, a changed listed file, a duplicate record, a path containing `..` and a malformed record. |
| Digest list approval | `test_vendor_digest_list_is_approved_before_it_is_read` refuses an unpinned list without opening it. It also refuses pinned lists outside `third_party/`, through `..` or a link, and anything that is no regular file. |
| Vendor source list | `test_vendor_sources_match_the_digest_list_exactly` configures a fixture. The compiled files come from the digest list. A planted or missing C file fails the configuration. |
| FW-019 private Opus headers | The compile gate rejected the pinned `opus.h`. `test_opus_headers_are_private_to_the_codec_implementation` failed before the fix. Only `components/opus/codec.cpp` can include that approved header directly. Its two pinned transitive headers pass dependency resolution. Other vendor files, unregistered headers, public headers and consumers remain excluded. |
| Vendor compile commands | `test_vendor_compile_commands_are_audited` accepts pinned units with the preset flags. It rejects a missing, planted or duplicate unit, missing or disabled sanitizer flags, an ignore list, a response or configuration file, `-Xclang`, `-Xarch` and another compiler. In the real build, removing `-fsanitize` from the vendor target failed the audit. |

Hosted CI runs one job per system and preset. `test_presets_run_every_stage` runs `tools/ci.sh` with stub tools and compares every stage and command of the three `--preset` runs with the full run. The cppcheck build is cached by archive digest, compiler and workflow, and only `main` saves it, before repository code runs.

## Open items

| Deferred finding | Owner | Suggested task |
|---|---|---|
| A raw Clang token can contain text resembling its location terminator | Firmware CI owner | Qualify a token format with unambiguous records and a synthetic location-like token regression. |
| uv and CPython license and notice records are missing | FW-003 dependency owner | Record bootstrap tool terms and redistribution notices. |
| Staged-snapshot coverage is a manual replay | Firmware CI owner | Add a permanent `check_index` partial-staging regression. |
| Gate self-linting is absent | Firmware CI owner | Pin and qualify Ruff, ShellCheck and actionlint. |
| The TODO task-ID and 40-line report checks are absent | Firmware CI owner | Implement the two reporting checks from the quality policy. |

The hosted macOS and Ubuntu jobs run on every push to `main` and to `gate/**` branches. The sim dialogue, golden media, wire vectors, N-client isolation, stack, actual target maps, packaged size and partition fit remain under their owning tasks. FW-066 owns `.github/workflows/t25s.yml` and qualifies the map parser on both real ESP-IDF profiles. Bench and release measurements are outside FW-049's smoke scope.

To undo this pass, restore the gate code, configuration, tests and docs from the owner's pre-pass snapshot. The ignored tool environment and build evidence can be recreated. The replay used no board, app deployment or live service.

## Review of FW-049

Author model `gpt-6.1-sol`, committed as `dcb9e5e`. The first four rounds reviewed the working tree before that commit.

| Round | Reviewer model | Score |
|---|---|---|
| 1 | gpt-6.3-astra | 6/10, changes requested |
| 2 | Gemini Neon | 7/10, changes requested |
| 3 | Gemini Neon | 8/10, changes requested |
| 4 | Gemini Neon | closing check, approved without a score |

W0 tasks extended the gates with their own reviews. Hosted run 50945667178 on `350e1e4` passed on Ubuntu and macOS.
