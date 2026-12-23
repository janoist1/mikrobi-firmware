"""Reconcile authored source, host build inputs and static analysis."""

import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tomllib
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from functools import cache
from pathlib import Path

import board_constants
import tidy_cache
from inventory import NATIVE, ROOT, git_paths, inventory, portable_edges, size_check
from toolchain import TASK_ID, host_policy, vendor_files

TUS = {".c", ".cc", ".cpp", ".cxx", ".c++", ".s", ".asm", ".m", ".mm", ".ixx", ".cppm"}
HEADERS = {".h", ".hh", ".hpp", ".hxx", ".h++"}
SANITIZERS = {"host-debug": "address,undefined", "host-tsan": "thread", "host-release": ""}
WARNING_FLAGS = {"-Wall", "-Wextra", "-Werror", "-Wshadow", "-Wconversion", "-Werror=trigraphs"}
TOOL_BIN = Path(sys.executable).absolute().parent
SUPPRESSION = re.compile(r"\bNOLINTNEXTLINE\(([a-z][a-zA-Z0-9.-]+)\)"
                         r"|\bNOLINT(?:NEXTLINE|BEGIN|END)?\b|clang-format\s+off|cppcheck-suppress")
PRAGMA = re.compile(r"^pragma\s+(?:(?:clang|GCC)\s+)?(?:diagnostic|system_header|warning|attribute)\b")
# Clang emits one location terminator per token, including multiline tokens.
TOKEN_END = re.compile(r"\tLoc=<<stdin>:\d+:\d+>\n")


def directives(path, compiler, lang):
    source = path.read_text()
    if not source:
        return
    standard = "c11" if lang == "c" else "c++17"
    result = subprocess.run(
        [compiler, f"-std={standard}", "-x", lang, "-fsyntax-only", "-Xclang", "-dump-raw-tokens", "-"],
        input=source, capture_output=True, text=True, check=True,
    )
    records = TOKEN_END.split(result.stderr)
    if records.pop() or not records:
        raise ValueError(f"{path.name}: missing or malformed Clang token output")
    line = []
    for record in records:
        kind, _, spelling = record.partition(" '")
        token, end, _ = spelling.partition("'\t")
        if not end:
            raise ValueError(f"{path.name}: malformed Clang token")
        if kind == "raw_identifier" and token in {"_Pragma", "__pragma"}:
            raise ValueError(f"{path.name}: use an explicit #pragma directive")
        if kind == "unknown" and "\n" in token:
            if line and line[0] == "#":
                yield "".join(line[1:]).strip()
            line.clear()
        elif not line and kind == "hash":
            line.append("#")  # Clang recognizes #, %: and the C11 ??= as hash tokens.
        elif line:
            line.append(" " if kind == "comment" else token)
        elif kind not in {"unknown", "comment"}:
            line.append("")
    if line and line[0] == "#":
        yield "".join(line[1:]).strip()


def approved(entry):
    return (TASK_ID.fullmatch(entry["task"]) and entry["reviewer"].strip()
            and entry["rationale"].strip())


def check_suppressions(files, policy):
    tidy = {(e["path"], e["line"], e["diagnostic"]) for e in policy["approvals"] if approved(e)}
    if len(tidy) != len(policy["approvals"]):
        raise ValueError("invalid or duplicate clang-tidy suppression approval")
    for path in files:
        for index, line in enumerate((ROOT / path).read_text().splitlines(), 1):
            for token in SUPPRESSION.finditer(line):
                key = (str(path), index, token[1])
                if key not in tidy:
                    raise ValueError(f"{path}:{index}: unapproved diagnostic or format suppression")
                tidy.remove(key)
    authored = set(map(str, files))
    cppcheck = {e["rule"] for e in policy.get("cppcheck", []) if approved(e)
                and re.fullmatch(r"[a-zA-Z]\w*:[^\s:*?]+:[1-9]\d*", e["rule"])
                and e["rule"].split(":")[1] in authored}
    rules = (ROOT / "tools/gates/cppcheck.suppressions").read_text().splitlines()
    if tidy or len(cppcheck) != len(policy.get("cppcheck", [])) or sorted(cppcheck) != sorted(rules):
        raise ValueError("unapproved cppcheck rule or unused suppression approval")


def expected_sources(sources):
    expected = {}
    for source in sources:
        if source.path.suffix.lower() not in TUS or source.category in {"vendor", "generated"}:
            continue
        if source.category == "platform":
            continue  # Compiled by the target only. tools/build/t25s.py reconciles these.
        expected[(ROOT / source.path).resolve()] = source.category
    portable = {str(path.relative_to(ROOT)) for path in expected if expected[path] == "portable"}
    listed = (ROOT / "components/portable_sources.txt").read_text().splitlines()
    if len(listed) != len(portable) or set(listed) != portable:
        raise ValueError("portable source manifest differs from authored portable sources")
    return expected


def allowed_headers(path, headers, edges, *, transitive=False):
    owner = next(component for component in edges if path.is_relative_to(component))
    allowed = {owner, *edges[owner]}
    pending = list(edges[owner]) if transitive else []
    while pending:
        dependencies = edges[pending.pop()] - allowed
        allowed.update(dependencies)
        pending.extend(dependencies)
    result = {header for header in headers
              if any(header.is_relative_to(ROOT / component) for component in allowed)}
    if path == Path("components/opus/codec.cpp"):
        names = ("opus.h", "opus_types.h", "opus_defines.h") if transitive else ("opus.h",)
        result.update(headers & {ROOT / "third_party/opus/include" / name for name in names})
    return result


def static_inputs():
    sources = inventory(vendor=vendor_files())
    size_check(ROOT, sources)
    compiled = expected_sources(sources)
    for path in git_paths():
        if path.name in {".clang-format", "_clang-format", ".clang-tidy", ".clang-format-ignore"}:
            if path not in {Path(".clang-format"), Path(".clang-tidy")}:
                raise ValueError(f"{path}: unapproved analysis configuration")
    files = [s.path for s in sources if s.category != "vendor" and s.path.suffix.lower() in NATIVE]
    # Tests and tools may name a board: they check it.
    board_constants.check([s.path for s in sources if s.category in {"portable", "host-platform", "platform"}
                           and s.path.suffix.lower() in NATIVE])
    check_suppressions(files, tomllib.loads((ROOT / "docs/quality/suppressions.toml").read_text()))
    formattable = [path for path in files if path.suffix.lower() not in {".s", ".asm"}]
    for start in range(0, len(formattable), 32):
        subprocess.run([TOOL_BIN / "clang-format", "--dry-run", "--Werror",
                        *formattable[start:start + 32]], cwd=ROOT, check=True)
    compiler = "clang" if sys.platform == "darwin" else "clang-18"
    portable = {source.path for source in sources if source.category == "portable"}
    edges = portable_edges()
    overrides = host_policy().get("header_languages", {})
    for path in formattable:
        owner = ROOT / source_owner(path, edges)
        lang = header_language(path, (tu for tu in compiled if tu.is_relative_to(owner)),
                               overrides.get(str(path)))
        for directive in directives(ROOT / path, compiler, lang):
            check_pragma(path, directive)
            if path in portable:
                portable_include(path, directive)


@dataclass(frozen=True)
class Compile:
    path: Path
    directory: Path
    command: list[str]


def reconcile(entries, expected):
    by_path = {}
    for entry in entries:
        cwd = Path(entry["directory"])
        path = (cwd / entry["file"]).resolve()
        if path in by_path:
            raise ValueError(f"duplicate compiled TU: {path.name}")
        by_path[path] = Compile(path, cwd, entry.get("arguments") or shlex.split(entry["command"]))
    missing = expected.keys() - by_path.keys()
    unexpected = by_path.keys() - expected.keys()
    if missing or unexpected:
        raise ValueError(
            f"compile inventory mismatch, missing: {sorted(p.name for p in missing)}, "
            f"unexpected: {sorted(p.name for p in unexpected)}"
        )
    return by_path


# Options that bring in further options, which an audit of the command line would not see.
INJECTED = ("@", "--config", "-Xclang", "-Xpreprocessor", "-Xassembler", "-Xarch", "-fplugin", "-specs=")


def warning_override(flag):
    return (
        flag in {"-w", "-trigraphs", "-fms-extensions", "-Qunused-arguments", "-isystem-after", "-fpermissive", "-ansi", "-x"}
        or flag.startswith(("-Wno", *INJECTED, "-fmodules", "--system-header-prefix",
                            "--no-system-header-prefix", "--sysroot", "-target", "--target"))
    )


def check_flags(compiled, category, preset, system_dirs=()):
    flags = compiled.command[1:]
    name = compiled.path.name
    if not WARNING_FLAGS <= set(flags) or any(map(warning_override, flags)):
        raise ValueError(f"{name}: required warning flags missing or overridden")
    standard = "-std=c11" if compiled.path.suffix == ".c" else "-std=c++17"
    if [f for f in flags if f.startswith(("-std=", "--std="))] != [standard]:
        raise ValueError(f"{name}: expected {standard}")
    for index, flag in enumerate(flags):
        if flag.startswith("-isysroot"):
            sdk = flag.removeprefix("-isysroot") or flags[index + 1]
            if sys.platform != "darwin" or Path(sdk).resolve() != mac_sdk():
                raise ValueError(f"{name}: unapproved SDK path")
        if flag.startswith("-isystem"):
            include = flag.removeprefix("-isystem") or flags[index + 1]
            if (compiled.directory / include).resolve() not in system_dirs:
                raise ValueError(f"{name}: unapproved system include directory")
        if flag.startswith(("-include", "-imacros", "-ivfsoverlay")):
            raise ValueError(f"{name}: forced include or virtual file overlay")
    check_profile(compiled, preset)
    if category == "portable" and compiled.path.suffix != ".c":
        if not {"-fno-exceptions", "-fno-rtti"} <= set(flags) or {
            "-fexceptions", "-frtti",
        } & set(flags):
            raise ValueError(f"{name}: portable C++ must disable exceptions and RTTI")


def check_profile(compiled, preset):
    """The sanitizer and assertion flags that authored and vendor code share."""
    flags = compiled.command[1:]
    name = compiled.path.name
    if any(f.startswith(INJECTED) for f in flags):
        raise ValueError(f"{name}: indirect compiler options")
    sanitizer = SANITIZERS[preset]
    expected = [f"-fsanitize={sanitizer}"] if sanitizer else []
    if [f for f in flags if f.startswith(("-fsanitize=", "-fno-sanitize="))] != expected:
        raise ValueError(f"{name}: incorrect sanitizer flags for {preset}")
    if sanitizer and not {"-fno-sanitize-recover=all", "-fno-omit-frame-pointer"} <= set(flags):
        raise ValueError(f"{name}: missing sanitizer runtime safety flags")
    if any(f.startswith("-fsanitize-") for f in flags):
        raise ValueError(f"{name}: unexpected sanitizer override")
    if (("-DNDEBUG" in flags) != (preset == "host-release")
            or any(f.startswith(("-UNDEBUG", "-DNDEBUG=")) for f in flags)):
        raise ValueError(f"{name}: wrong NDEBUG state for {preset}")


def host_vendor(vendor, policy):
    """Without the vendors that say platform = "target". Only tools/build/t25s.py compiles those."""
    platforms = {name: entry.get("platform", "all") for name, entry in policy["vendor"].items()}
    if not set(platforms.values()) <= {"all", "target"}:
        raise ValueError("invalid vendor platform")
    target = {Path(entry["notice"]).parent for name, entry in policy["vendor"].items()
              if platforms[name] == "target"}
    return {path for path in vendor if not any(path.is_relative_to(tree) for tree in target)}


def check_vendor(graph, vendor, authored, compiler, preset):
    """Audit what the build graph compiles besides authored code, which the lint database hides."""
    entries = [entry for entry in graph if Path(entry["file"]).suffix.lower() in TUS
               and (Path(entry["directory"]) / entry["file"]).resolve() not in authored]
    expected = {(ROOT / path).resolve() for path in vendor if path.suffix.lower() in TUS}
    compiled = reconcile(entries, dict.fromkeys(expected))
    for item in compiled.values():
        if Path(item.command[0]).resolve() != compiler:
            raise ValueError(f"{item.path.name}: compiled with an unreviewed compiler")
        check_profile(item, preset)
    return len(compiled)


def preprocess_flags(compiled):
    flags = iter(compiled.command[1:])
    for flag in flags:
        if flag in {"-o", "-MF", "-MT", "-MQ", "-MJ"}:
            next(flags)
        elif flag not in {"-c", "-MD", "-MMD", "-MP"} and (
            str(flag).startswith("-") or (compiled.directory / flag).resolve() != compiled.path
        ):
            yield flag


@cache
def mac_sdk():
    return Path(subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()).resolve()


@cache
def resource_root(compiler):
    return Path(subprocess.check_output([compiler, "-print-resource-dir"], text=True).strip()).resolve()


@cache
def include_search(compiler, flags, directory, lang):
    result = subprocess.run(
        [compiler, *flags, "-E", "-v", "-x", lang, "-"], cwd=directory,
        input="", capture_output=True, text=True, check=True,
    )
    _, marker, rest = result.stderr.partition('#include "..." search starts here:')
    quote, angled, rest = rest.partition("#include <...> search starts here:")
    system, end, _ = rest.partition("End of search list.")
    if not (marker and angled and end and system.strip()):
        raise ValueError("compiler did not report header search paths")
    return tuple(tuple((directory / line.strip()).resolve() for line in section.splitlines()
                       if line.strip() and not line.endswith(" (framework directory)"))
                 for section in (quote, system))


@cache
def standard_headers():
    policy = tomllib.loads((ROOT / "docs/quality/portable_headers.toml").read_text())
    return frozenset(policy["c11"] + policy["cpp17"])


def portable_include(path, directive, search=None, headers=(), roots=()):
    if not re.match(r"^(?:include(?:_next)?|import|embed)\b", directive):
        return
    match = re.fullmatch(r'include\s*(?:"([^"]+)"|<([^>]+)>)', directive)
    name = (match[1] or match[2]) if match else ""
    standard = name in standard_headers()
    if not name or Path(name).is_absolute() or (match[2] and not standard):
        raise ValueError(f"{path.name}: forbidden portable {directive}")
    if search is None:
        return
    quoted, angled = search
    for directory in (path.parent, *quoted, *angled) if match[1] else angled:
        candidate = (directory / name).resolve()
        if candidate.is_file():
            if ((match[1] and candidate in headers)
                    or (standard and any(candidate.is_relative_to(root) for root in roots))):
                return
            break
    raise ValueError(f"{path.name}: forbidden portable {directive}")


def validate_deps(output, directory, headers, roots, source):
    target, sep, body = output.replace("\\\n", "").partition(":")
    if target.strip() != "gate" or not sep:
        raise ValueError("invalid compiler dependency output")
    paths = {(directory / word.replace("$$", "$")).resolve() for word in shlex.split(body)}
    if source not in paths:
        raise ValueError(f"{source.name}: dependency output missing source")
    for path in paths - {source}:
        if path in headers:
            continue
        if path.is_relative_to(ROOT) or not any(path.is_relative_to(system) for system in roots):
            raise ValueError(f"{source.name}: nonportable resolved dependency {path.name}")


def check_pragma(path, directive):
    if PRAGMA.match(directive):
        raise ValueError(f"{path.name}: diagnostic pragma is forbidden")


def check_portable(compiled, language, headers, edges):
    path = compiled.path
    flags = tuple(preprocess_flags(compiled))
    compiler = compiled.command[0]
    search = include_search(compiler, flags, compiled.directory, language)
    sdk = ("-isysroot", str(mac_sdk())) if sys.platform == "darwin" else ()
    roots = (*include_search(compiler, sdk, ROOT, language)[1], resource_root(compiler))
    relative = path.relative_to(ROOT)
    direct = allowed_headers(relative, headers, edges)
    for directive in directives(path, compiler, language):
        check_pragma(path, directive)
        portable_include(path, directive, search, direct, roots)
    found = subprocess.check_output(
        [compiler, *flags, "-x", language, "-M", "-MF", "-", "-MT", "gate", path],
        cwd=compiled.directory, text=True,
    )
    allowed = allowed_headers(relative, headers, edges, transitive=True)
    validate_deps(found, compiled.directory, allowed, roots, path)


def selected_compiler(name):
    if sys.platform == "darwin":
        path = subprocess.check_output(["xcrun", "--find", name], text=True).strip()
    else:
        path = shutil.which(name)
    if not path:
        raise ValueError("reviewed compiler is unavailable")
    return Path(path).resolve()


def source_owner(path, edges):
    return next((p for p in edges if path.is_relative_to(p)), Path(*path.parent.parts[:2]))


def header_language(path, candidates, override):
    suffixes = {tu.suffix for tu in candidates}
    language = override or ("c" if path.suffix == ".c" or (
        path.suffix.lower() == ".h" and (not suffixes or ".c" in suffixes)
    ) else "c++")
    if language not in {"c", "c++"}:
        raise ValueError(f"{path.name}: invalid header language {language}")
    return language


def target_sources(database):
    reply = database.parent / ".cmake/api/v1/reply"
    index = json.loads(max(reply.glob("index-*.json")).read_text())
    model = json.loads((reply / next(obj["jsonFile"] for obj in index["objects"]
                                     if obj["kind"] == "codemodel")).read_text())
    source_dir = Path(model["paths"]["source"])
    return [{(source_dir / item["path"]).resolve() for item in
             json.loads((reply / target["jsonFile"]).read_text()).get("sources", [])}
            for target in model["configurations"][0]["targets"]]


def header_profile(header, owner, compiled, targets, compilers, override, preset):
    owners = [target for target in targets if header in target] or [
        target for target in targets if any(p.is_relative_to(owner) for p in target & compiled.keys())
    ]
    if len(owners) > 1:
        raise ValueError(f"{header.name}: declare a unique owning target with target_sources")
    candidates = owners[0] & compiled.keys() if owners else set()
    language = header_language(header, candidates, override)
    units = (compiled[p] for p in candidates if (p.suffix == ".c") == (language == "c"))
    profiles = {(tu.directory, tu.command[0], *preprocess_flags(tu)) for tu in units}
    if profiles:
        return [Compile(header, directory, list(command)) for directory, *command in sorted(profiles)], language
    compiler = compilers["CC" if language == "c" else "CXX"]
    standard = "c11" if language == "c" else "c++17"
    portable = owner.is_relative_to(ROOT / "components")
    cxx_flags = ["-fno-exceptions", "-fno-rtti"] if portable and language == "c++" else []
    shared = ROOT / ("components" if portable else "host")
    sdk = ["-isysroot", str(mac_sdk())] if sys.platform == "darwin" else []
    profile = [f"-fsanitize={SANITIZERS[preset]}"] if SANITIZERS[preset] else ["-DNDEBUG"]
    return [Compile(header, ROOT, [str(compiler), f"-std={standard}", *sorted(WARNING_FLAGS),
                                   "-I", str(shared), "-I", str(owner), "-I", str(owner / "include"),
                                   *sdk, *profile, *cxx_flags])], language


def analyzer_files():
    """Files that identify the analyzer and the system headers. Only macOS pins the headers as one SDK."""
    if sys.platform != "darwin":
        return None
    package = next(TOOL_BIN.parent.glob("lib/python*/site-packages/clang_tidy/data/bin/clang-tidy"))
    return package, mac_sdk() / "SDKSettings.json"


def run_each(commands):
    """Run independent checks a few at a time. Finish all of them, then fail if any failed."""
    def run(job):
        command, directory, *cached = job
        entry = tidy_cache.entry(*cached, ROOT) if cached else None
        if entry and entry.exists():
            return subprocess.CompletedProcess(command, 0, "")
        result = subprocess.run(command, cwd=directory, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if result.returncode == 0:
            tidy_cache.remember(entry)
        return result

    with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        jobs = [pool.submit(run, job) for job in commands]
    failures = []
    for job in jobs:
        if error := job.exception():
            failures.append(error)
            continue
        result = job.result()
        print(result.stdout, end="", flush=True)
        if result.returncode:
            failures.append(subprocess.CalledProcessError(result.returncode, result.args))
    if failures:
        raise failures[0]


def analysis(database, preset):
    policy = host_policy()
    vendor = host_vendor(vendor_files(policy=policy), policy)
    system_dirs = {ROOT / parent for path in vendor for parent in path.parents if len(parent.parts) > 1}
    sources = inventory(vendor=vendor_files(policy=policy))
    expected = expected_sources(sources)
    database = database.resolve()
    compiled = reconcile(json.loads(database.read_text()), expected)
    targets = target_sources(database)
    headers = {ROOT / s.path for s in sources if s.category == "portable"
               and s.path.suffix.lower() not in TUS}
    headers.update(ROOT / path for path in vendor if path.parent == Path("third_party/opus/include"))
    edges = portable_edges()
    compilers = {var: selected_compiler(os.environ[var]) for var in ("CC", "CXX")}
    tidy = [TOOL_BIN / "clang-tidy", f"--config-file={ROOT / '.clang-tidy'}", "--warnings-as-errors=*"]
    lint, files, tools = [], [ROOT / path for path in git_paths()], analyzer_files()
    for path, item in compiled.items():
        language = "c" if path.suffix == ".c" else "c++"
        if Path(item.command[0]).resolve() != compilers["CC" if language == "c" else "CXX"]:
            raise ValueError(f"{path.name}: compiled with an unreviewed compiler")
        check_flags(item, expected[path], preset, system_dirs)
        if expected[path] == "portable":
            check_portable(item, language, headers, edges)
        lint.append(([*tidy, "-p", database.parent, path], ROOT, [*item.command, *tidy], path, files, tools))
    overrides = policy.get("header_languages", {})
    for source in sources:
        if source.path.suffix.lower() in TUS or source.category not in {"portable", "host-platform"}:
            continue
        owner = source_owner(source.path, edges)
        header = ROOT / source.path
        profiles, lang = header_profile(header, ROOT / owner, compiled, targets, compilers,
                                        overrides.pop(str(source.path), None), preset)
        for item in profiles:
            if source.category == "portable":
                check_portable(item, lang, headers, edges)
            else:
                for directive in directives(header, item.command[0], lang):
                    check_pragma(header, directive)
            if header.suffix.lower() in HEADERS:
                command = [*tidy, header, "--", "-x", f"{lang}-header", *item.command[1:]]
                lint.append((command, item.directory, command, header, files, tools))
    if overrides:
        raise ValueError("unused header language overrides")
    graph = json.loads(subprocess.check_output([TOOL_BIN / "ninja", "-t", "compdb"], cwd=database.parent))
    vendored = check_vendor(graph, vendor, compiled.keys(), compilers["CC"], preset)
    run_each(lint)
    print(f"{preset}: {len(compiled)} compiled and analyzed authored TUs, {vendored} vendor TUs audited")


if __name__ == "__main__":
    try:
        match sys.argv[1:]:
            case ["format"]:
                static_inputs()
            case ["compile", database, preset] if preset in SANITIZERS:
                analysis(Path(database), preset)
            case _:
                sys.exit("Usage: source.py format | compile DATABASE PRESET")
    except (OSError, KeyError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"Source gate: {error}")
