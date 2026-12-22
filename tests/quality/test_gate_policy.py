"""Regression cases for authored inputs, build coverage, and review bypasses."""

import hashlib
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/gates"))
from dependencies import load, validate_actions, validate_artifacts, validate_installation, validate_terms
from host_tests import check_runtime, verify_inventory, verify_results
from inventory import ROOT, Source, classify, size_check, source_kind
from source import (
    WARNING_FLAGS, Compile, allowed_headers, check_flags, check_pragma, check_suppressions, check_vendor, directives,
    header_profile, include_search, portable_include, reconcile, run_each,
    validate_deps,
)
from toolchain import audit_build_inputs, vendor_files, verify_platform


class GatePolicyTest(unittest.TestCase):
    def test_parallel_lint_finishes_every_check_and_keeps_failures(self):
        with tempfile.TemporaryDirectory() as temp:
            def job(name, code):
                script = f"import pathlib,sys; pathlib.Path({name!r}).touch(); print({name!r}); sys.exit({code})"
                return [sys.executable, "-c", script], temp

            names = [f"file{i}" for i in range(9)]
            for broken in (0, 4, 8):
                for name in names:
                    (Path(temp) / name).unlink(missing_ok=True)
                output = io.StringIO()
                with self.subTest(broken=broken), redirect_stdout(output), self.assertRaises(
                    subprocess.CalledProcessError
                ):
                    run_each([job(name, 3 if i == broken else 0) for i, name in enumerate(names)])
                self.assertEqual(sorted(p.name for p in Path(temp).iterdir()), names)
                self.assertEqual(output.getvalue().split(), names)
            for name in names:
                (Path(temp) / name).unlink()
            output = io.StringIO()
            with redirect_stdout(output), self.assertRaises(OSError):
                run_each([(["./absent-tool"], temp), *(job(name, 0) for name in names)])
            self.assertEqual(sorted(p.name for p in Path(temp).iterdir()), names)
            self.assertEqual(output.getvalue().split(), names)
            with redirect_stdout(io.StringIO()):
                run_each([job(name, 0) for name in names])

    def test_repository_classification_and_line_budget(self):
        for name in ("src/session.cpp", "components/session/session.cpp"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "unclassified source"):
                classify(Path(name), ".cpp")
        self.assertEqual(classify(Path("host/audio/device.cpp"), ".cpp"), "host-platform")
        self.assertEqual(classify(Path("host/audio/device.h"), ".h"), "host-platform")
        for name in ("host/cmake/portable.cmake", "components/gate_smoke/kernel.C", "components/gate_smoke/filter.inl",
                     "components/gate_smoke/parser.inc", "tools/audio_helper.cpp", "CMakeLists.txt"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                path = Path(name)
                (root / path.parent).mkdir(parents=True, exist_ok=True)
                (root / path).write_bytes(b"// fixture\n" * 600)
                kind = source_kind(root, path)
                self.assertTrue(kind)
                source = Source(path, classify(path, kind))
                size_check(root, [source])
                (root / path).write_bytes(b"// fixture\n" * 601)
                with self.assertRaisesRegex(ValueError, "601 physical lines"):
                    size_check(root, [source])
                (root / path).write_bytes(b"// fixture\r" * 601)
                with self.assertRaisesRegex(ValueError, "use LF"):
                    size_check(root, [source])

    def test_compile_database_requires_all_and_only_expected_sources(self):
        expected = {ROOT / "core.cpp": "portable", ROOT / "test.cpp": "test"}
        entry = {"directory": str(ROOT), "file": "core.cpp", "command": "clang++ -c core.cpp"}
        with self.assertRaisesRegex(ValueError, "missing: .*test.cpp"):
            reconcile([entry], expected)
        with self.assertRaisesRegex(ValueError, "unexpected: .*platform.cpp"):
            reconcile([entry, {**entry, "file": "platform.cpp"}], expected)
        with self.assertRaisesRegex(ValueError, "duplicate compiled TU"):
            reconcile([entry, entry], expected)

    def test_portable_header_spelling_and_resolution(self):
        compiler = os.environ.get("CXX", "clang++")
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp).resolve()
            unit = path / "core.cpp"
            flags = ("-std=c++17", "-I", str(path))
            search = include_search(compiler, flags, path, "c++")
            _, roots = include_search(compiler, (), path, "c++")
            prefix = "constexpr int kHz = 16'000;\n// ' /*\n"
            for body in ("#if 0\n#include <unistd.h>\n#endif", "%:include <unistd.h>",
                         "#include_next <cstdint>", "#include HEADER",
                         '#include "../unapproved.hpp"'):
                with self.subTest(body=body), self.assertRaisesRegex(ValueError, "forbidden portable"):
                    unit.write_text(prefix + body + "\n// */\n")
                    for directive in directives(unit, compiler, "c++"):
                        portable_include(unit, directive, search, set(), roots)
            for name in ("netdb.h", "syslog.h", "zlib.h", "dispatch/dispatch.h",
                         "os/log.h", "SDL2/SDL.h", "./stdint.h"):
                with self.subTest(name=name), self.assertRaisesRegex(ValueError, "forbidden portable"):
                    portable_include(unit, f"include <{name}>")
            unit.write_text(prefix + "#\\\npragma clang diagnostic ignored \"-Wconversion\"\n")
            with self.assertRaisesRegex(ValueError, "diagnostic pragma"):
                for directive in directives(unit, compiler, "c++"):
                    check_pragma(unit, directive)
            header = path / "hal" / "storage.hpp"
            header.parent.mkdir()
            header.touch()
            with self.assertRaisesRegex(ValueError, "forbidden portable"):
                portable_include(unit, 'include "hal/storage.hpp"', search, set(), roots)
            with self.assertRaisesRegex(ValueError, "forbidden portable"):
                portable_include(unit, 'include "hal/storage.hpp"', search, set(), (path,))
            unit.write_text(
                "constexpr int kRate = 16'000;\n/*\n#include <freertos/FreeRTOS.h>\n*/\n"
                "// Don't change\n#include <stdint.h>\n"
                '#include \\\n "hal/storage.hpp"\n#include <variant>\n#include <cstdint>\n#include <atomic>\n'
            )
            for directive in directives(unit, compiler, "c++"):
                portable_include(unit, directive, search, {header}, roots)

            (path / "cstdint").touch()
            unit.write_text("#include <cstdint>\n")
            with self.assertRaisesRegex(ValueError, "forbidden portable"):
                portable_include(unit, "include <cstdint>", search, {path / "cstdint"}, roots)
            dependencies = subprocess.check_output(
                [compiler, "-I", path, "-M", "-MT", "gate", unit], text=True,
            )
            with self.assertRaisesRegex(ValueError, "nonportable resolved dependency cstdint"):
                validate_deps(dependencies, path, set(), roots, unit)
        a, b, c = map(Path, ("components/a", "components/b", "components/c"))
        headers = {ROOT / component / "fixture.hpp" for component in (a, b, c)}
        edges = {a: {b}, b: {c}, c: set()}
        self.assertEqual(allowed_headers(a / "core.cpp", headers, edges),
                         {ROOT / component / "fixture.hpp" for component in (a, b)})
        self.assertEqual(allowed_headers(a / "core.cpp", headers, edges, transitive=True), headers)

    def test_opus_headers_are_private_to_the_codec_implementation(self):
        codec = Path("components/opus")
        edges = {codec: set(), Path("components/other"): {codec}}
        public = ROOT / "third_party/opus/include"
        api = public / "opus.h"
        closure = {api, public / "opus_types.h", public / "opus_defines.h"}
        headers = closure | {public / "opus_custom.h", public.parent / "celt/arch.h"}
        unit = codec / "codec.cpp"
        self.assertEqual(allowed_headers(unit, headers, edges), {api})
        self.assertEqual(allowed_headers(unit, headers, edges, transitive=True), closure)
        self.assertFalse(allowed_headers(unit, headers - {api}, edges))
        for path in (codec / "codec.hpp", Path("components/other/use.cpp")):
            for transitive in (False, True):
                self.assertFalse(allowed_headers(path, headers, edges, transitive=transitive))

    def test_c11_trigraphs_in_source_and_header(self):
        compiler = os.environ.get("CC", "clang")
        with tempfile.TemporaryDirectory() as temp:
            owner = ROOT / "components/gate_smoke"
            candidates = {owner / "core.c"}
            profile = Compile(owner / "core.c", owner, [compiler, "-std=c11"])
            unit = Path(temp) / "fixture.c"
            header = owner / "fixture.h"
            _, language = header_profile(header, owner, {profile.path: profile},
                                         [candidates], {}, None, "host-debug")
            self.assertEqual(language, "c")
            for path, lang in ((unit, "c"), (unit.with_suffix(".h"), language)):
                path.write_text('??=pragma clang diagnostic ignored "-Wconversion"\n')
                with self.assertRaisesRegex(ValueError, "diagnostic pragma"):
                    for directive in directives(path, compiler, lang):
                        check_pragma(path, directive)
                path.write_text("#if 0\n??=include <unistd.h>\n#endif\n")
                with self.assertRaisesRegex(ValueError, "forbidden portable"):
                    for directive in directives(path, compiler, lang):
                        portable_include(path, directive)
                path.write_text("??=define FIXTURE 1\n")
                result = subprocess.run([compiler, "-std=c11", "-Werror=trigraphs", "-x", lang,
                                         "-fsyntax-only", path], capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("[-Werror,-Wtrigraphs]", result.stderr)

    def test_effective_warning_language_and_sanitizer_flags(self):
        flags = ["clang++", *sorted(WARNING_FLAGS),
                 "-DNDEBUG", "-fno-exceptions", "-fno-rtti", "-std=c++17"]
        missing = [flag for flag in flags if flag != "-Werror=trigraphs"]
        with self.assertRaisesRegex(ValueError, "warning flags"):
            check_flags(Compile(ROOT / "fixture.cpp", ROOT, missing), "portable", "host-release")
        for option, message in (
            ("-w", "warning flags"), ("-Wno-error", "warning flags"),
            ("-fexceptions", "disable exceptions"), ("-frtti", "disable exceptions"),
            ("-fno-sanitize=all", "sanitizer flags"), ("-UNDEBUG", "NDEBUG"),
            ("--system-header-prefix=components", "warning flags"), ("-std=gnu++17", "expected -std"),
            ("-ansi", "warning flags"), ("--std=gnu++17", "expected -std"),
        ):
            with self.subTest(option=option), self.assertRaisesRegex(ValueError, message):
                check_flags(Compile(ROOT / "fixture.cpp", ROOT, flags + [option]),
                            "portable", "host-release")
        with self.assertRaisesRegex(ValueError, "expected -std=c11"):
            check_flags(Compile(ROOT / "fixture.c", ROOT, flags), "portable", "host-release")

    def test_vendor_system_paths_and_owning_target_header_profiles(self):
        flags = ["clang++", *sorted(WARNING_FLAGS), "-DNDEBUG", "-std=c++17"]
        approved = ROOT / "third_party/fixture/include"
        owner = ROOT / "host/desktop"
        headless = Compile(owner / "headless.cpp", ROOT, flags)
        desktop = Compile(owner / "desktop.cpp", ROOT, [*flags, "-isystem", str(approved)])
        check_flags(desktop, "host-platform", "host-release", {approved})
        with self.assertRaisesRegex(ValueError, "unapproved system include"):
            check_flags(desktop, "host-platform", "host-release", {approved.parent})
        header = owner / "screen.hpp"
        compiled = {tu.path: tu for tu in (headless, desktop)}
        targets = [{headless.path}, {desktop.path, header}]
        (item,), lang = header_profile(header, owner, compiled, targets, {}, None, "host-release")
        self.assertEqual(lang, "c++")
        self.assertIn(str(approved), item.command)
        with self.assertRaisesRegex(ValueError, "unique owning target"):
            header_profile(header, owner, compiled, [{headless.path}, {desktop.path}], {}, None, "host-release")
        owner = ROOT / "components/fixture"
        (item,), _ = header_profile(owner / "include/fixture/api.hpp", owner, {}, [],
                                    {"CXX": "clang++"}, None, "host-release")
        self.assertIn(str(owner / "include"), item.command)

    def test_dependency_mismatches_and_new_acquisition(self):
        policy = load("docs/quality/dependencies.toml")
        entry = policy["packages"]["clang-format"]
        with self.assertRaisesRegex(ValueError, "license disagrees"):
            validate_terms("clang-format", {**entry, "license": "MIT"})
        with self.assertRaisesRegex(ValueError, "unknown notice platform"):
            validate_terms("clang-format", {**entry, "notices": {"macos:LICENSE": []}})
        with self.assertRaisesRegex(ValueError, "installed distribution mismatch"):
            validate_installation(policy, [], "mikrobi-firmware-tools", "darwin")
        package = next(p for p in load("uv.lock")["package"] if p["name"] == "clang-format")
        package["wheels"][0]["hash"] = "sha256:" + "f" * 64
        with self.assertRaisesRegex(ValueError, "artifact inventory differs"):
            validate_artifacts(package, entry)
        with tempfile.TemporaryDirectory() as temp:
            path = Path("CMakeLists.txt")
            (Path(temp) / path).write_text("# FetchContent_Declare(other GIT_REPOSITORY fixture)")
            audit_build_inputs(Path(temp), [path], set())
            (Path(temp) / path).write_text("FetchContent_Declare(other GIT_REPOSITORY fixture)")
            with self.assertRaisesRegex(ValueError, "undeclared CMake dependency"):
                audit_build_inputs(Path(temp), [path], set())
        with self.assertRaisesRegex(ValueError, "unapproved Clang"):
            verify_platform({"compiler": ["reviewed"], "sdk": []}, "other", "")
        profile = {"compiler": ["Apple clang version 17.0"], "sdk": ["15.5"]}
        verify_platform(profile, "Apple clang version 17.0.2 (clang-synthetic)", "15.5")
        with self.assertRaisesRegex(ValueError, "unapproved macOS SDK"):
            verify_platform(profile, "Apple clang version 17.0.2 (clang-synthetic)", "15.2")
        exception = {"compiler": "Apple clang version 18.1.0 (clang-synthetic)",
                     "sdk": "16.2", "task": "FW-049", "reviewer": "synthetic",
                     "rationale": "synthetic exception"}
        profile["exception"] = exception
        verify_platform(profile, exception["compiler"], exception["sdk"])
        exception["reviewer"] = ""
        with self.assertRaisesRegex(ValueError, "unapproved Clang"):
            verify_platform(profile, exception["compiler"], exception["sdk"])
        policy = load("docs/quality/host.toml")
        entry = policy["vendor"]["doctest"]
        vendor_files(policy={"vendor": {"doctest": {**entry, "task": "FW-003"}}})
        with self.assertRaisesRegex(ValueError, "invalid vendor approval"):
            vendor_files(policy={"vendor": {"doctest": {**entry, "task": "other"}}})

    def test_only_pinned_opt_in_host_sdl_lookup_is_approved(self):
        option = 'option(MIKROBI_HOST_SDL "Enable SDL host drivers" OFF)\n'
        lookup = "find_package(SDL3 3.4.22 EXACT CONFIG REQUIRED)"
        block = option + f"if(MIKROBI_HOST_SDL)\n    {lookup}\nendif()\n"
        host = Path("host/CMakeLists.txt")
        other = Path("host/desktop/CMakeLists.txt")
        header = Path("third_party/sdl3/include/SDL3/SDL.h")
        audio = header.with_name("SDL_audio.h")
        vendor = {header, audio}
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / other.parent).mkdir(parents=True)
            for path, text, files in (
                (host, block, {header}), (host, block, {audio}),
                (other, block, vendor), (other, block.removeprefix(option), vendor),
                (host, block.removeprefix(option), vendor),
                (host, block.replace("OFF", "ON"), vendor),
                (host, block.replace("if(MIKROBI_HOST_SDL)", "if(TRUE)"), vendor),
                (host, lookup, vendor),
                (host, block.replace("3.4.22", "3.4.21"), vendor),
                (host, block.replace("EXACT ", ""), vendor),
                (host, block.replace("find_package", "find_library"), vendor),
                (host, block + lookup, vendor), (host, block * 2, vendor),
                (host, block + "find_package(Other)", vendor),
                (host, "set(MIKROBI_HOST_SDL ON)\n" + block, vendor),
                (host, block + option, vendor),
                (host, 'set(SDL3_DIR "fixture")\n' + block, vendor),
                (other, 'SET ( "SDL3_ROOT" fixture)', vendor),
                (other, "set(ENV{SDL3_DIR} fixture)", vendor),
                (host, "set(CMAKE_PREFIX_PATH fixture)\n" + block, vendor),
                (host, "list(APPEND CMAKE_PREFIX_PATH fixture)\n" + block, vendor),
                (other, 'list(PREPEND "CMAKE_PREFIX_PATH" fixture)', vendor),
            ):
                with self.subTest(path=path, text=text, files=files):
                    (root / path).write_text(text)
                    with self.assertRaisesRegex(ValueError, "undeclared CMake dependency"):
                        audit_build_inputs(root, [path], files)
            (root / host).write_text(block)
            with patch("toolchain.host_policy", return_value={"vendor": {"sdl3": {"version": "3.4.21"}}}):
                with self.assertRaisesRegex(ValueError, "undeclared CMake dependency"):
                    audit_build_inputs(root, [host], vendor)
            audit_build_inputs(root, [host], vendor)

    def test_vendor_digest_list_is_pinned_and_covers_each_file(self):
        def sha(data):
            return hashlib.sha256(data).hexdigest()

        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            vendor = root / "third_party/fixture"
            vendor.mkdir(parents=True)
            (vendor / "LICENSE").write_bytes(b"terms\n")
            (vendor / "core.c").write_bytes(b"int core;\n")
            listing = "third_party/fixture/SHA256SUMS"

            def check(content, pinned=None):
                (root / listing).write_text(content)
                files = {listing: pinned or sha(content.encode()),
                         "third_party/fixture/LICENSE": sha(b"terms\n")}
                return vendor_files(root, {"vendor": {"fixture": {
                    "task": "FW-061", "url": "https://example.invalid/", "license": "Apache-2.0",
                    "notice": "third_party/fixture/LICENSE", "digest_list": listing, "files": files}}})

            record = f"{sha(b'int core;' + bytes([10]))}  core.c\n"
            self.assertEqual(check(record), {Path(listing), Path("third_party/fixture/LICENSE"),
                                             Path("third_party/fixture/core.c")})
            for content, pinned, message in (
                (record, "0" * 64, "unpinned or modified vendor digest list"),
                (record + record, None, "digest mismatch or duplicate"),
                (record.replace("core.c", "../escape.c"), None, "invalid vendor path"),
                (record.replace("  ", " *"), None, "malformed vendor digest record"),
            ):
                with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                    check(content, pinned)
            (vendor / "core.c").write_bytes(b"int changed;\n")
            with self.assertRaisesRegex(ValueError, "digest mismatch"):
                check(record)

    def test_vendor_digest_list_is_approved_before_it_is_read(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "root"
            vendor = root / "third_party/fixture"
            vendor.mkdir(parents=True)
            outside = Path(temp) / "outside"
            outside.write_text("")
            digest = hashlib.sha256(b"").hexdigest()
            (vendor / "linked").symlink_to(outside)
            (vendor / "directory").mkdir()
            (root / "third_party/away").symlink_to(temp)

            def check(listing, pinned=True):
                notice = "third_party/fixture/LICENSE"
                files = {notice: digest, **({listing: digest} if pinned else {})}
                return vendor_files(root, {"vendor": {"fixture": {
                    "task": "FW-061", "url": "https://example.invalid/", "license": "Apache-2.0",
                    "notice": notice, "digest_list": listing, "files": files}}})

            for listing, pinned, message in (
                # A missing file shows that the refusal comes before any read.
                ("third_party/fixture/absent", False, "unpinned or modified vendor digest list"),
                (str(outside), False, "unpinned or modified vendor digest list"),
                (str(outside), True, "invalid vendor path"),
                ("third_party/../../outside", True, "invalid vendor path"),
                ("docs/list", True, "invalid vendor path"),
                ("third_party/fixture/linked", True, "no regular file"),
                ("third_party/away/outside", True, "no regular file"),
                ("third_party/fixture/directory", True, "no regular file"),
            ):
                with self.subTest(listing=listing, pinned=pinned), \
                        self.assertRaisesRegex(ValueError, message):
                    check(listing, pinned)

    def test_vendor_compile_commands_are_audited(self):
        vendor = {Path("third_party/fixture/library/one.c"), Path("third_party/fixture/one.h")}
        authored = {(ROOT / "host/main.cpp").resolve()}
        safe = "-fsanitize=thread -fno-sanitize-recover=all -fno-omit-frame-pointer"

        def entry(name, flags=safe, compiler="/reviewed/clang"):
            return {"directory": str(ROOT), "file": str(ROOT / name),
                    "command": f"{compiler} -Wall {flags} -c {name}"}

        def audit(*entries, preset="host-tsan"):
            # Links and archives are part of the build graph, too.
            graph = [entry("host/main.cpp"), {**entry("x"), "file": "one.c.o", "command": "ar one.c.o"},
                     *entries]
            return check_vendor(graph, vendor, authored, Path("/reviewed/clang"), preset)

        one = "third_party/fixture/library/one.c"
        self.assertEqual(audit(entry(one)), 1)
        self.assertEqual(audit(entry(one, "-DNDEBUG"), preset="host-release"), 1)
        for entries, message in (
            ([], "missing: .*one.c"),
            ([entry(one), entry("third_party/fixture/library/planted.c")], "unexpected: .*planted.c"),
            ([entry(one), entry(one)], "duplicate compiled TU"),
            ([entry(one, "")], "incorrect sanitizer flags"),
            ([entry(one, safe + " -fno-sanitize=all")], "incorrect sanitizer flags"),
            ([entry(one, "-fsanitize=thread")], "sanitizer runtime safety"),
            ([entry(one, safe + " -fsanitize-ignorelist=list")], "sanitizer override"),
            ([entry(one, safe, "/other/clang")], "unreviewed compiler"),
            *(([entry(one, f"{safe} {hidden}")], "indirect compiler options") for hidden in (
                "@flags.rsp", "--config=flags.cfg", "-Xclang -fno-sanitize=all",
                "-Xarch_arm64 -fno-sanitize=all")),
        ):
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                audit(*entries)

    def test_vendor_sources_match_the_digest_list_exactly(self):
        tools = Path(sys.executable).absolute().parent
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            library = root / "vendor/library"
            library.mkdir(parents=True)
            for name in ("one.c", "two.c"):
                (library / name).write_text("")
            listing = root / "vendor/SHA256SUMS"
            listing.write_text("".join(f"{'0' * 64}  library/{name}\n"
                                       for name in ("one.c", "one.h", "two.c")))
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.24)\nproject(fixture NONE)\n"
                f'include("{ROOT}/host/platform/vendor_sources/CMakeLists.txt")\n'
                'mikrobi_vendor_sources(sources "${CMAKE_CURRENT_SOURCE_DIR}/vendor")\n'
                'message(STATUS "sources=${sources}")\n')

            def configure():
                return subprocess.run(
                    [tools / "cmake", "-S", root, "-B", root / "build", "-G", "Ninja",
                     f"-DCMAKE_MAKE_PROGRAM={tools / 'ninja'}"], capture_output=True, text=True)

            accepted = configure()
            self.assertEqual(accepted.returncode, 0, accepted.stderr)
            self.assertRegex(accepted.stdout, r"sources=\S+/library/one\.c;\S+/library/two\.c\n")
            (library / "planted.c").write_text("")
            refused = configure()
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn("differ from the approved", refused.stderr)
            (library / "planted.c").unlink()
            (library / "two.c").unlink()
            self.assertNotEqual(configure().returncode, 0)

    def test_notice_declarations_cover_supported_platforms(self):
        entry = load("docs/quality/dependencies.toml")["packages"]["pyyaml"]
        checksums = entry["notices"]["licenses/LICENSE"]
        for prefix, missing in (("mac", "linux"), ("linux", "mac")):
            notices = {f"{prefix}:licenses/LICENSE": checksums}
            with self.assertRaisesRegex(ValueError, f"missing notice declarations for .*{missing}"):
                validate_terms("fixture", {**entry, "notices": notices})
        mac_only = {"mac:licenses/LICENSE": checksums}
        validate_terms("fixture", {**entry, "platform": "darwin", "notices": mac_only})
        with self.assertRaisesRegex(ValueError, "empty notice digest list"):
            validate_terms("fixture", {**entry, "notices": {**mac_only, "linux:LICENSE": []}})

    def test_workflow_action_approvals_cover_yaml_nodes(self):
        policy = {"actions": {"approved/action": {"revision": "a" * 40, "license": "MIT"}}}
        pinned = "approved/action@" + "a" * 40
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "fixture.yml"
            for step in (f'- {{ "uses": {pinned} }}', f"- uses: {pinned}"):
                path.write_text(f"jobs:\n  fixture:\n    steps:\n      {step}\n")
                validate_actions(policy, [path])
            for step in ("- { uses: unapproved/action@main }",
                         "- uses: approved/action@" + "a" * 39,
                         f"- {{uses: unapproved/action@main, uses: {pinned}}}"):
                path.write_text(f"jobs:\n  fixture:\n    steps:\n      {step}\n")
                with self.assertRaisesRegex(ValueError, "unapproved workflow action"):
                    validate_actions(policy, [path])
            policy["actions"]["approved/action"]["revision"] = "main"
            path.write_text("jobs: {fixture: {uses: approved/action@main}}\n")
            with self.assertRaisesRegex(ValueError, "unapproved workflow action"):
                validate_actions(policy, [path])

    def test_hosted_jobs_cover_the_whole_gate(self):
        text = (ROOT / ".github/workflows/ci.yml").read_text()
        workflow = yaml.safe_load(text)
        self.assertEqual(workflow[True]["push"], {"branches": ["main", "gate/**"]})
        self.assertEqual(workflow["permissions"], {"contents": "read"})
        self.assertNotIn("secrets", text)
        self.assertEqual(list(workflow["jobs"]), ["host"])
        host = workflow["jobs"]["host"]
        presets = sorted(p["name"] for p in json.loads(
            (ROOT / "host/CMakePresets.json").read_text())["configurePresets"] if not p.get("hidden"))
        self.assertEqual(host["strategy"], {"fail-fast": False, "matrix": {
            "os": ["macos-15", "ubuntu-24.04"], "preset": presets}})
        self.assertFalse({"if", "continue-on-error", "permissions"} & set(host))
        gates = [s for s in host["steps"] if s.get("name") == "Run repository gates"]
        self.assertEqual(gates, [{"name": "Run repository gates",
                                  "run": "tools/ci.sh --preset ${{ matrix.preset }}"}])
        script = (ROOT / "tools/ci.sh").read_text()
        self.assertIn(f"presets=({' '.join(presets)})\n", script)
        for arguments in (["--preset", "host"], ["--preset"], ["--preset", ""], ["host-debug"],
                          ["--preset", "host-debug host-tsan"], ["--fast", "--preset"]):
            result = subprocess.run(["bash", str(ROOT / "tools/ci.sh"), *arguments],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2, arguments)

    def test_missing_disabled_and_skipped_ctest(self):
        build = ROOT / "build"
        test = {"name": "case", "properties": [{"name": "DISABLED", "value": True}]}
        with self.assertRaisesRegex(ValueError, "missing or duplicate host tests"):
            verify_inventory([], {"case"}, build)
        with self.assertRaisesRegex(ValueError, "disabling"):
            verify_inventory([test], {"case"}, build)
        with tempfile.TemporaryDirectory() as temp:
            build = Path(temp).resolve()
            binary = build / "second_test"
            binary.touch()
            case = {"name": "hal::case, with comma", "command": [str(binary), r"--test-case=case\, with comma"],
                    "properties": [{"name": "TIMEOUT", "value": 35}]}
            prefixes = {"second_test": "hal::"}
            self.assertEqual(verify_inventory([case], {case["name"]}, build, prefixes),
                             ({case["name"]}, {binary}))
            case["command"][1] = "--test-case=case"
            with self.assertRaisesRegex(ValueError, "does not select"):
                verify_inventory([case], {case["name"]}, build, prefixes)
            path = build / "report.xml"
            path.write_text('<testsuite><testcase name="case"><skipped/></testcase></testsuite>')
            with self.assertRaisesRegex(ValueError, "execution differs"):
                verify_results(path, {"case"})

    def test_sanitizer_test_binary_requires_exact_runtime_set(self):
        with patch("host_tests.subprocess.check_output", return_value="__asan_init __ubsan_handle_add"):
            check_runtime(Path("fixture"), "host-debug")
        with patch("host_tests.subprocess.check_output", return_value="__asan_init __ubsan_handle_add __tsan_init"):
            with self.assertRaisesRegex(ValueError, "incorrect host-debug sanitizer runtime linkage"):
                check_runtime(Path("fixture"), "host-debug")
        for platform, symbols in (("darwin", "__tsan_init"), ("linux", "__tsan_init __ubsan_handle_add")):
            with patch("host_tests.sys.platform", platform), patch("host_tests.subprocess.check_output",
                                                                    return_value=symbols):
                check_runtime(Path("fixture"), "host-tsan")

    def test_suppressions_require_matching_approval_for_each_token(self):
        with tempfile.TemporaryDirectory() as temp, patch("source.ROOT", Path(temp)):
            root = Path(temp)
            (root / "tools/gates").mkdir(parents=True)
            rules = root / "tools/gates/cppcheck.suppressions"
            rules.touch()
            path = Path("fixture.cpp")
            approved = "// NOLINTNEXTLINE(clang-analyzer-core.NullDereference)"
            policy = {"approvals": [{"path": str(path), "line": 1,
                                    "diagnostic": "clang-analyzer-core.NullDereference", "task": "FW-049",
                                    "rationale": "synthetic", "reviewer": "synthetic"}]}
            (root / path).write_text(approved)
            check_suppressions([path], policy)
            (root / path).write_text(approved.replace("NullDereference", "DivisionByZero"))
            with self.assertRaisesRegex(ValueError, "unapproved diagnostic"):
                check_suppressions([path], policy)
            (root / path).write_text(approved + " NOLINT(*) clang-format off")
            with self.assertRaisesRegex(ValueError, "unapproved diagnostic"):
                check_suppressions([path], policy)
            rules.write_text("unusedVariable:fixture.cpp:1\n")
            with self.assertRaisesRegex(ValueError, "unapproved cppcheck"):
                check_suppressions([], {"approvals": []})
            approval = {**policy["approvals"][0], "rule": rules.read_text().strip()}
            (root / path).write_text("// Synthetic source\n")
            check_suppressions([path], {"approvals": [], "cppcheck": [approval]})

    def test_notice_path_cannot_be_substituted_and_empty_files_fail(self):
        from importlib.metadata import PathDistribution

        from dependencies import digest, validate_notice_files

        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            info = root / "synthetic-1.0.dist-info"
            nested = root / "synthetic/include"
            nested.mkdir(parents=True)
            info.mkdir()
            (info / "METADATA").write_text("Name: synthetic\nVersion: 1.0\n")
            (nested / "LICENSE.txt").write_text("approved fixture notice")
            record = info / "RECORD"
            record.write_text("synthetic-1.0.dist-info/METADATA,,\nsynthetic/include/LICENSE.txt,,\n")
            wheel = PathDistribution(info)
            expected = {"licenses/LICENSE.txt": [digest(b"approved fixture notice")]}
            with self.assertRaisesRegex(ValueError, "missing installed notice"):
                validate_notice_files("synthetic", wheel, expected)
            (info / "licenses").mkdir()
            (info / "licenses/LICENSE.txt").write_text("")
            with record.open("a") as out:
                out.write("synthetic-1.0.dist-info/licenses/LICENSE.txt,,\n")
            with self.assertRaisesRegex(ValueError, "notice digest mismatch"):
                validate_notice_files("synthetic", wheel, expected)

    def test_legitimate_source_paths_are_not_ignored(self):
        paths = ["components/store/nvs.cpp", "components/store/nvs_store.hpp",
                 "components/media/data/pcm.cpp", "tests/local/socket_test.cpp"]
        result = subprocess.run(["git", "check-ignore", "--no-index", *paths], cwd=ROOT,
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, "")
