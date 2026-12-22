"""Skip clang-tidy for inputs it already passed. Opt-in through MIKROBI_TIDY_CACHE (a local directory).

The key covers everything the analysis reads: the preprocessed input with comments, line markers
and macro definitions, the analysis arguments, the configuration and the analyzer binary. Only clean
results are remembered. Hosted CI leaves the variable unset and always analyzes every file.
"""
import hashlib
import os
import subprocess
from functools import cache
from pathlib import Path

DEPENDENCY_FLAGS = {"-MD", "-MMD"}
DEPENDENCY_VALUES = {"-MF", "-MT", "-MQ", "-o"}


def directory():
    value = os.environ.get("MIKROBI_TIDY_CACHE")
    return Path(value) if value else None


@cache
def file_digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def preprocess_command(command, source):
    """Turn one compile command into its preprocessing twin, without output or dependency files."""
    result, skip = [str(command[0])], False
    for argument in map(str, command[1:]):
        if skip:
            skip = False
        elif argument in DEPENDENCY_VALUES:
            skip = True
        elif argument not in DEPENDENCY_FLAGS | {"-c", str(source)}:
            result.append(argument)
    return [*result, "-E", "-C", "-dD", str(source)]


def entry(tidy, unit, root):
    """Return where a clean result of this exact input is remembered, or None without a usable key."""
    store = directory()
    if store is None:
        return None
    command = preprocess_command(unit.command, unit.path)
    run = subprocess.run(command, cwd=unit.directory, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if run.returncode or run.stderr:
        return None
    digest = hashlib.sha256()
    # The macro dump carries the compiler version, so the analyzer and its configuration complete the key.
    tools = [file_digest(Path(tidy[0]).resolve()), file_digest(root / ".clang-tidy")]
    for part in (*tools, *tidy, *command, run.stdout):
        data = part if isinstance(part, bytes) else str(part).encode()
        # Worktrees of one repository share results, their location is not an input.
        data = data.replace(str(root).encode(), b"<root>")
        digest.update(len(data).to_bytes(8, "big") + data)
    return store / digest.hexdigest()


def remember(path):
    if path:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
