"""Project PR-005 synthetic inputs independently from their expected outcomes."""
from hashlib import sha256
import json
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parents[2]
CONTRACT = ROOT / "tests/harness/contract"


def admission(case):
    """HTTP has no wire Event. Exercise ADM with a host-only synthetic listener."""
    state = case["preconditions"]
    demo = state["listener"] == "demo"
    route = "/mikrobi/v1/" + ("demo/" if demo else "")
    now = state["now_ms"]

    def request(step):
        headers = step["headers"]
        path, query, _ = step["path"].partition("?")
        issue = demo and path == route + "session"
        if path != route and not issue or step["method"] != ("POST" if issue else "GET"):
            return 404
        if query:
            return 400
        if not issue and (headers.get("upgrade") != "websocket" or
                          headers.get("sec-websocket-protocol") != "mikrobi.v1"):
            return 426
        if demo:
            if headers.get("origin") != state["origin"]:
                return 403
            if issue:
                return 204 if step["challenge_passed"] else 403
            grant = state.get("grants", {}).get(headers.get("cookie", "").removeprefix("mikrobi_demo="))
            if not grant or grant.get("used") or now >= grant["until_ms"]:
                return 401
            grant["used"] = True
        else:
            record = state["credentials"].get(headers.get("authorization", "").removeprefix("Bearer "))
            if not record or record.get("revoked") or not record["from_ms"] <= now < record["until_ms"]:
                return 401
            if record["profile"] not in state["profiles"]:
                return 403
            if record.get("bindings", 1) != 1:
                return 409
        return 101 if state.get("free_slots", 1) else 503

    for step, expected in zip(case["input"], case["expected"], strict=True):
        if "revoke" in step:
            state["credentials"][step["revoke"]]["revoked"] = True
            actual = dict(result="close", code="policy", close=1008)
        else:
            actual = dict(http=request(step))
        if actual != expected:
            raise ValueError(case["id"])


def control(value):
    return json.dumps(value, separators=(",", ":")).encode().hex()


def message(step):
    if "event" in step:
        return step["event"]
    if "text" in step:
        return step["from"] + "t" + step["text"].encode().hex()
    return step["from"] + ("t" if "frame" in step else "b") + step["hex"]


def response(msg):
    if msg["type"] != "media":
        return "t" + control(dict(v=1, sid="s1", **msg))
    header = struct.pack(">BBHIII", 1, msg["final"], 0, msg["stream"], msg["seq"], msg["sample"])
    return "b" + header.hex() + msg["payload"]


def project(case, out):
    pre = case["preconditions"]
    state = pre.get("state", {})
    ids = state.get("opened", {})
    stream = state.get("stream", {})
    offer = pre.get("offer")
    config = pre.get("server", {})
    profile = pre.get("negotiated", {})
    policy = dict(type="hello", v=1, board=config.get("board", "sim"), build="test",
                  minor=config.get("minor", 0), max_payload=config.get("max_payload", 512),
                  up=config.get("durations", [20, 60]), down=config.get("durations", [20, 60]),
                  caps=config.get("caps", ["half_duplex", "cancel", "playout"]))
    start = dict(type="hello_ack", v=1, sid="s1", minor=0, utc_ms=0, resume_state="fresh", **profile)
    print(case["id"], case["direction"][-1], (offer or policy)["board"], control(offer or policy),
          control(start) if profile else "-", state.get("turn", {}).get("phase", "idle"),
          ids.get("turn", 0), ids.get("up", 0), ids.get("down", 0),
          stream.get("packets", 0), stream.get("samples", 0), file=out)
    records = pre.get("records", {})
    print(len(records), file=out)
    for sid, record in records.items():
        print(sid, int(record["scope"] == pre["scope"]), record["age_ms"],
              record["last_retired_turn"], file=out)
    print(len(case["input"]), file=out)
    for step, expected in zip(case["input"], case["expected"], strict=True):
        print(message(step), expected.get("code", expected.get("reason", expected["result"])),
              expected.get("close", 0), file=out)
        if "media" in expected:
            m = expected["media"]
            print("frame", m["stream"], m["seq"], m["sample"], int(m["final"]),
                  m["payload_bytes"], m["duration_ms"], m["samples"], m["end"], file=out)
        elif "packets" in expected:
            print("end", expected["packets"], expected["valid_samples"], expected["trimmed_samples"], file=out)
        elif "selected" in expected:
            restored = expected.get("restored_turns", [])
            if restored != list(range(1, len(restored) + 1)):
                raise ValueError(case["id"])
            print("profile", control(dict(type="hello_ack", v=1, sid="s1", utc_ms=0,
                                          **expected["selected"])), len(restored), file=out)
        else:
            print("none", file=out)
        replies = expected.get("messages", expected.get("replies", []))
        print(len(replies), *(response(m) for m in replies), file=out)


def main(out):
    lock = json.loads((CONTRACT / "lock.json").read_bytes())
    print(lock["schema"]["digest"], file=out)
    for path in sorted((CONTRACT / "v1/vectors").glob("*.json")):
        data = path.read_bytes()
        if sha256(data).hexdigest() != lock["files"][str(path.relative_to(ROOT))]:
            raise ValueError(path.stem)
        vectors = json.loads(data)["vectors"]
        print(path.stem, len(vectors), file=out)
        for case in vectors:
            if not case["input"]:
                raise ValueError(case["id"])
            if path.stem == "admission":
                admission(case)
                print(case["id"], file=out)
            else:
                project(case, out)


if __name__ == "__main__":
    with Path(sys.argv[1]).open("w", encoding="ascii") as output:
        main(output)
