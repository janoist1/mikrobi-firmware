"""FW-050. Preflight an offline simulation target, then require manual approval.

Only the no-argument dry run and --dry-run may omit both checks. Capture requires
--capture --target FILE --operator-token N. The owner supplies a regular JSON file
with target host_sim, positive integer previous and operator aliases, and approved,
exclusive and recovery all true. N repeats the operator alias as explicit consent
for this synthetic run. It is a public confirmation token, never a credential.
No hardware target or transport is supported. FW-007 owns future device records.

Each reader belongs to the caller and delimits exactly one synthetic attempt.
Only validated PR-001 records leave the CLI, including failed attempts. Reject
invalid inputs silently so paths, malformed fields and arguments cannot leak.
"""

from io import BytesIO
import json
from pathlib import Path
import stat

from tools.trace import capture, contract

_WAKE = (b"LATENCY reason=turn wake=0 button=- resume=- open=1 opened=6 listen=8 "
         b"up1=90 tts_start=110 down1=175 pcm1=182 tts_stop=300\n")
_EXAMPLE = Path(__file__).resolve().parents[2] / "tests/harness/contract/metrics/examples/wake.json"


def _unique(items):
    result = dict(items)
    if len(result) != len(items):
        raise ValueError
    return result


def preflight(path: Path) -> int:
    if path.suffix != ".json":
        raise ValueError
    info = path.lstat()
    if not stat.S_ISREG(info.st_mode) or info.st_size > 1024:
        raise ValueError
    target = json.loads(path.read_bytes(), object_pairs_hook=_unique)
    if type(target) is not dict or set(target) != {
        "target", "previous", "operator", "approved", "recovery", "exclusive"
    }:
        raise ValueError
    if target["target"] != "host_sim" or not all(
        target[key] is True for key in ("approved", "recovery", "exclusive")
    ):
        raise ValueError
    for key in ("previous", "operator"):
        if type(target[key]) is not int or not 1 <= target[key] <= 0xffffffff:
            raise ValueError
    return target["operator"]


def authorize(operator: int, token: str):
    if token != str(operator):
        raise ValueError


def diagnostics(readers):
    environment = json.loads(_EXAMPLE.read_bytes())["record"]["environment"]
    return [
        capture(reader).record(run=1, attempt=i, ordinal=i, origin="wake", cohort="warm",
                               environment=environment, reply_class="ordinary")
        for i, reader in enumerate(readers, 1)
    ]


def main(args):
    try:
        match args:
            case [] | ["--dry-run"]:
                pass
            case ["--capture", "--target", path, "--operator-token", token]:
                authorize(preflight(Path(path)), token)
            case _:
                return 2
        records = diagnostics([BytesIO(_WAKE)])
        for record in records:
            contract.validate(record)
        print(json.dumps(records, allow_nan=False))
    except (OSError, ValueError, KeyError, TypeError, RecursionError):
        return 2
    return 0
