"""Skip clang-tidy for inputs it already passed. Opt-in through MIKROBI_TIDY_CACHE, never under CI.

The key covers raw bytes, never preprocessed text: macro provenance and inactive branches change
diagnostics too. It holds the source, every repository file that any include in it could name in any
branch, the arguments, the configuration, the SDK and the analyzer binary. Only clean results are kept.
"""
import hashlib
import os
import re
from functools import cache
from pathlib import Path

# Matches every place a file name can enter, including inactive branches and __has_include.
NAMED = re.compile(rb'(?:include|include_next|import|embed|has_embed|has_include|has_include_next)(?:__)?\s*\(?\s*(["<])([^">\n]+)[">]')
# A computed include, a trigraph or a spliced directive cannot be followed by the pattern above.
OPAQUE = re.compile(rb'(?:#|%:)\s*(?:include|include_next|import|embed)\s+[^"<\s]|\?\?=|include[^\n]*\\\n|\\\r?\n[^\n]*include')


def directory():
    value = os.environ.get("MIKROBI_TIDY_CACHE")
    return Path(value) if value and not (os.environ.get("CI") or os.environ.get("GITHUB_ACTIONS")) else None


@cache
def file_bytes(path):
    return Path(path).read_bytes()


@cache
def file_digest(path):
    return hashlib.sha256(file_bytes(path)).digest()


def reachable(source, files, vendor):
    """Return the source and every known file an include could reach, or None if one cannot be followed.

    Reviewed vendor files may name absent optional headers: one that appears later becomes an input.
    Their computed includes make every repository header an input.
    """
    by_name = {}
    for path in files:
        by_name.setdefault(path.name, []).append(path)
    headers = [path for path in files if path.suffix in {".h", ".hh", ".hpp", ".inc", ".inl"}]
    found, pending = {source}, [source]
    while pending:
        path = pending.pop()
        text, reviewed, candidates = file_bytes(path), path.is_relative_to(vendor), []
        if OPAQUE.search(text):
            if not reviewed:
                return None
            candidates += headers
        for quote, name in NAMED.findall(text):
            # Any file with this name counts. Search paths can only narrow the choice.
            named = by_name.get(name.decode(errors="replace").rsplit("/", 1)[-1], [])
            if quote == b'"' and not named and not reviewed:
                return None
            candidates += named
        pending += set(candidates) - found
        found.update(candidates)
    return sorted(found)


def entry(command, source, files, tools, root):
    """Return where a clean result of this exact input is remembered, or None if it has no sound key."""
    store = directory() if tools else None
    inputs = reachable(source, files, root / "third_party") if store else None
    if inputs is None:
        return None
    digest = hashlib.sha256()
    place = str(root)
    if any(b"__FILE__" in file_bytes(path) for path in inputs):
        digest.update(place.encode())
    header_filter = re.search(rb"HeaderFilterRegex: '([^']+)'", file_bytes(root / ".clang-tidy"))
    parts = [str(bool(header_filter and re.search(header_filter[1].decode(), place + "/"))).encode()]
    # Worktrees of one repository share results. Only argument and file names are made relative.
    parts += [str(part).replace(place, "<root>").encode() for part in command]
    for path in inputs:
        parts += [str(path).replace(place, "<root>").encode(), file_digest(path)]
    parts += [file_digest(tool) for tool in (*tools, root / ".clang-tidy")]
    for part in parts:
        digest.update(len(part).to_bytes(8, "big") + part)
    return store / digest.hexdigest()


def remember(path):
    if path:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
