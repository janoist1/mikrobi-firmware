"""Project pinned synthetic vectors to lifecycle inputs and independent expectations."""

from hashlib import sha256
import json
from pathlib import Path
import re
import sys


def project(case, output):
    # Keep the command verbatim, including timeout. Pass local checks separately.
    installed = None
    for step in case["steps"]:
        action = step["action"]
        check = "good"
        if action == "offer":
            manifest = step["manifest"]
            if manifest["pack"] != "pack1":
                check = "incompatible"
            elif manifest["sha256"] == installed:
                check = "installed"
        elif action == "finish":
            data = step["image"].encode()
            if len(data) != manifest["size"] or sha256(data).hexdigest() != manifest["sha256"]:
                check = "bad"
        if step.get("outcome") == "confirmed" and step["last"] == manifest["selection"]:
            installed = manifest["sha256"]
        print(case["id"], action, check, manifest["selection"], step.get("elapsed_ms", 0),
              step["expect"], step["running"], step["selected"], step.get("last", -2),
              step.get("attempts", -1), step.get("outcome", "-"), file=output)


def control(message, device):
    match message["type"]:
        case "wake_event" if message["greeting"]:
            return "greeting"
        case "notify" | "cue" | "goodbye":
            return message["type"]
        case "cancel":
            return "abort" if device else "peer_cancel"
        case "listen_close":
            return "close_input" if device else "peer_close"
        case "media_begin":
            return "filler" if message["role"] == "filler" else "answer"
        case "playout":
            return "drain" if message["drained"] else "progress"
        case other:
            return {"listen_open": "commit", "reply_begin": "reply", "media_end": "end_media",
                    "turn_end": "finish", "cancelled": "ack", "call": "call"}[other]


def sid(value):
    # Give the live s1 and foreign s0 distinct positive IDs. Zero means absent.
    return {"s1": 1, "s0": 2}[value]


def confirmation(case, output):
    offer = case["preconditions"]["offer"]
    item, = case["input"]
    expected, = case["expected"]
    ack = json.loads(item["text"])
    assert ack["type"] == "hello_ack"
    previous = sid(offer["resume"]["sid"]) if "resume" in offer else 0
    print(case["id"], previous, sid(ack["sid"]), int("resume" in ack["caps"]),
          ack["resume_state"], expected["result"], expected.get("close", 0),
          expected.get("selected", {}).get("resume_state", "-"), file=output)


def turn_steps(case, output):
    pre = case["preconditions"]
    initial = pre.get("state", {})
    ids = initial.get("opened", {})
    turn = ids.get("turn", 0)
    phase = initial.get("turn", {}).get("phase", "idle")
    expressions = "expressions" in pre["negotiated"]["caps"]
    for item, expected in zip(case["input"], case["expected"], strict=True):
        message = {}
        if "event" in item:
            action = item["event"]
        elif "hex" in item:
            action = "callback" if item["from"] == "D" else "packet"
            message["stream"] = int.from_bytes(bytes.fromhex(item["hex"])[4:8])
        else:
            message = json.loads(item["text"])
            action = control(message, item["from"] == "D")
            turn = message.get("turn", turn)
        responses = expected.get("messages", expected.get("replies", []))
        if len(responses) > 1:
            raise ValueError("unexpected response count")
        response = responses[0] if responses else {}
        identifier = re.fullmatch(r"[a-zA-Z0-9_-]{1,64}", message.get("emotion", ""))
        print(case["id"], phase, ids.get("turn", 0), ids.get("up", 0), ids.get("down", 0),
              action, sid(message.get("sid", "s1")), turn,
              message.get("stream", message.get("playback_stream", 0)),
              message.get("played", message.get("sample", 0)), expected["result"], expected.get("close", 0),
              response.get("type", "-"), response.get("turn", 0), response.get("playback_stream", 0),
              response.get("played", 0), message.get("kind", message.get("role", "-")),
              message.get("outcome", "failed"), message.get("next", "idle"),
              int(expressions), int(bool(identifier)), file=output)


def device_vectors(directory, turn, resume):
    rows = json.loads(Path(__file__).with_name("coverage.json").read_bytes())
    routes = {(file, name): route for file, name, route in rows}
    for path in sorted(directory.glob("*.json")):
        for case in json.loads(path.read_bytes())["vectors"]:
            if case["direction"] != "S->D":
                continue
            route = routes.pop((path.stem, case["id"]))
            if route == "Resume":
                confirmation(case, resume)
            elif route == "Turn":
                turn_steps(case, turn)
            elif " needs " not in route:
                raise ValueError(case["id"])
    if routes:
        raise ValueError("unknown vector IDs")


if __name__ == "__main__":
    with Path(sys.argv[2]).open("w", encoding="ascii") as output:
        for case in json.loads(Path(sys.argv[1]).read_bytes())["cases"]:
            project(case, output)
    with Path(sys.argv[4]).open("w", encoding="ascii") as turn, \
            Path(sys.argv[5]).open("w", encoding="ascii") as resume:
        device_vectors(Path(sys.argv[3]), turn, resume)
