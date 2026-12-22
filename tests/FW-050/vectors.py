"""Project pinned synthetic vectors to lifecycle inputs and independent expectations."""

from hashlib import sha256
import json
from pathlib import Path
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


def fencing(case, output):
    initial = case["preconditions"].get("state", {})
    if initial and initial["turn"]["phase"] != "thinking":
        raise ValueError("unexpected start phase")
    ids = initial.get("opened", {})
    turn = ids.get("turn", 0)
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
            turn = message["turn"]
        responses = expected.get("messages", expected.get("replies", []))
        if len(responses) > 1:
            raise ValueError("unexpected response count")
        response = responses[0] if responses else {}
        print(case["id"], ids.get("turn", 0), ids.get("up", 0), ids.get("down", 0), action,
              int(message.get("sid", "s1").removeprefix("s")), turn, message.get("stream", 0),
              message.get("played", 0), expected["result"], expected.get("close", 0),
              response.get("type", "-"), response.get("turn", 0), response.get("playback_stream", 0),
              response.get("played", 0), message.get("kind", message.get("role", "-")), file=output)


if __name__ == "__main__":
    with Path(sys.argv[2]).open("w", encoding="ascii") as output:
        for case in json.loads(Path(sys.argv[1]).read_bytes())["cases"]:
            project(case, output)
    with Path(sys.argv[4]).open("w", encoding="ascii") as output:
        for case in json.loads(Path(sys.argv[3]).read_bytes())["vectors"]:
            if case["direction"] == "S->D":
                fencing(case, output)
