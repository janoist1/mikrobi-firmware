"""Read-only PR-001 artifacts from mikrobi-server/contracts/metrics."""

from hashlib import sha256
import json
from pathlib import Path

SERVER_REVISION = "68bb773eabef9f95c0dad39442b84636823667fc"
REVISION = "metrics-v1.0"
DIGESTS = {
    "metrics.v1.json": "de8ca66b998e9990436541f97c9ccfb53507e6eb5808da253f781159307cf712",
    "intervals.v1.json": "ae0d0ccfa0dc8c5c4128a0aed27eacb3550f85ada943c3ef15a2614ea615072c",
}


def _read(name):
    data = Path(__file__).with_name(name).read_bytes()
    if sha256(data).hexdigest() != DIGESTS[name]:
        raise ValueError("metric artifact digest mismatch")
    artifact = json.loads(data)
    if artifact["revision"] != REVISION:
        raise ValueError("metric revision mismatch")
    return artifact


REGISTRY = _read("metrics.v1.json")
REGISTRY["intervals"] = _read("intervals.v1.json")["intervals"]
MAX_MS = (REGISTRY["field_types"]["offset_us"]["maximum"] - 1) // 1000


def _check(spec, value):
    if "ref" in spec:
        spec = REGISTRY["field_types"][spec["ref"]] | spec
    if value is None and spec.get("nullable"):
        return
    match spec["type"]:
        case "enum":
            allowed = spec.get("values") or REGISTRY[spec["values_from"]]
            if type(value) is str and value in allowed:
                return
        case "integer":
            if type(value) is int and spec["minimum"] <= value <= spec["maximum"]:
                return
        case "object":
            fields = spec["fields"]
            if type(value) is dict and value.keys() <= fields.keys():
                for key, field in fields.items():
                    if field.get("required") or key in value:
                        _check(field, value.get(key))
                return
        case "markers":
            if type(value) is dict and value.keys() == {"device"} and type(value["device"]) is dict:
                for key, offset in value["device"].items():
                    if REGISTRY["events"].get(key, {}).get("clock") != "device":
                        raise ValueError("invalid device event")
                    _check(REGISTRY["field_types"][spec["values_ref"]], offset)
                return
    raise ValueError("invalid device metric")


def validate(record):
    """Check only the device probe's record subset. Errors never contain input."""
    if type(record) is not dict or {"samples", "server_capture_samples"} & record.keys():
        raise ValueError("invalid device record")
    _check(REGISTRY["privacy"]["record"], record)
    required = REGISTRY["cohort_environment"].get(record["cohort"], {})
    if not required.items() <= record["environment"].items():
        raise ValueError("inconsistent display cohort")
