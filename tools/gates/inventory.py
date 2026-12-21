"""Classify repository source inputs before running downstream gates."""

import subprocess
import tomllib
from graphlib import CycleError, TopologicalSorter
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NATIVE = {
    ".c", ".cc", ".cpp", ".cxx", ".c++", ".h", ".hh", ".hpp", ".hxx", ".h++",
    ".inc", ".inl", ".ipp", ".tpp", ".s", ".asm", ".m", ".mm", ".ixx", ".cppm",
}
CODE = NATIVE | {
    ".py", ".pyi", ".sh", ".bash", ".zsh", ".ps1", ".cmake", ".rs", ".go", ".java", ".kt",
    ".js", ".jsx", ".ts", ".tsx", ".mjs", ".cjs", ".css", ".scss", ".html",
    ".vue", ".svelte", ".lua", ".rb", ".pl", ".php", ".sql", ".swift", ".ex",
    ".fish", ".ksh", ".mk", ".bzl", ".cu", ".proto",
}
BUILD_NAMES = {"CMakeLists.txt", "Makefile", "GNUmakefile", "Dockerfile", "Containerfile"}


@dataclass(frozen=True)
class Source:
    path: Path
    category: str


def git_paths(root: Path = ROOT) -> list[Path]:
    result = subprocess.check_output(
        ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
        cwd=root,
    )
    paths = sorted({Path(name.decode("utf-8")) for name in result.split(b"\0") if name})
    for path in paths:
        candidate = root / path
        if candidate.is_symlink() or not candidate.is_file():
            raise ValueError(f"{path}: inventory requires a regular file")
    return paths


def source_kind(root: Path, path: Path) -> str:
    suffix = path.suffix.lower()
    if suffix == ".cmake" and path.is_relative_to("host/cmake"):
        return "build"
    if suffix in CODE:
        return suffix
    if path.name in {"portable_sources.txt", "sdkconfig.defaults"} or suffix == ".defaults":
        return "build"
    if (
        path.name in BUILD_NAMES
        or path.name.startswith(("Dockerfile.", "Containerfile."))
        or path.name in {"CMakePresets.json", "CMakeUserPresets.json", "pyproject.toml"}
        or path.is_relative_to(".github/workflows")
    ):
        return "build"
    with (root / path).open("rb") as source:
        return "script" if source.read(2) == b"#!" else ""


def size_check(root: Path, sources: list[Source]) -> None:
    for source in sources:
        if source.category in {"vendor", "generated"}:
            continue
        data = (root / source.path).read_bytes()
        if b"\r" in data:
            raise ValueError(f"{source.path}: use LF line endings")
        lines = data.count(b"\n") + int(bool(data) and not data.endswith(b"\n"))
        if lines > 600:
            raise ValueError(f"{source.path}: {lines} physical lines exceed 600")


def portable_edges(root: Path = ROOT) -> dict[Path, set[Path]]:
    policy = tomllib.loads((root / "docs/quality/host.toml").read_text())["portable"]
    edges = {Path(path): set(map(Path, dependencies)) for path, dependencies in policy.items()}
    for path, dependencies in edges.items():
        if (
            not path.is_relative_to("components") or len(path.parts) < 2 or ".." in path.parts
            or not dependencies <= edges.keys()
            or any(other != path and other.is_relative_to(path) for other in edges)
        ):
            raise ValueError(f"{path}: invalid portable component or dependency")
    try:
        tuple(TopologicalSorter(edges).static_order())
    except CycleError as error:
        raise ValueError("portable component dependency cycle") from error
    if not edges:
        raise ValueError("no portable component policy")
    return edges


def classify(path: Path, kind: str, components: dict[Path, set[Path]] | None = None) -> str:
    if components is None:
        components = portable_edges()
    if any(path.is_relative_to(component) for component in components) and kind in NATIVE:
        return "portable"
    if path.is_relative_to("main") and kind in NATIVE:
        return "platform"
    if path.is_relative_to("host") and kind in NATIVE:
        return "host-platform"
    if path.is_relative_to("tests"):
        return "test"
    if kind == "build" or path.parts[0] in {"tools", ".githooks"}:
        return "tooling"
    raise ValueError(f"{path}: unclassified source ({kind})")


def inventory(root: Path = ROOT, *, vendor: set[Path] | None = None) -> list[Source]:
    result = []
    remaining = set(vendor or ())
    components = portable_edges(root)
    for path in git_paths(root):
        if path in remaining:
            remaining.remove(path)
            result.append(Source(path, "vendor"))
            continue
        if path.name == ".gitignore" and path != Path(".gitignore"):
            raise ValueError(f"{path}: nested ignore rules require inventory review")
        kind = source_kind(root, path)
        if kind:
            result.append(Source(path, classify(path, kind, components)))
        elif path.parts[0] in {"src", "components", "host", "main", "tests", "tools"} and (
            path.name != ".gitkeep" and path.suffix not in {
                ".md", ".txt", ".json", ".yaml", ".yml", ".ldmap", ".suppressions", ".csv",
            }
        ):
            raise ValueError(f"{path}: unrecognized source or fixture type")
        elif path.parts[0] in {"third_party", "assets", "managed_components"} and path.name != ".gitkeep":
            raise ValueError(f"{path}: unmanaged vendor, generated file or asset")
    if remaining:
        raise ValueError(f"missing reviewed vendor files: {sorted(map(str, remaining))}")
    return result
