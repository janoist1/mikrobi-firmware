"""Keep only structural fields from the four extra synthetic device cases."""

import json
from pathlib import Path
import sys

tests = Path(__file__).resolve().parents[1]
routes = json.loads((tests / "FW-050/coverage.json").read_bytes())
with Path(sys.argv[1]).open("w", encoding="ascii") as output:
    for source, name, route in routes:
        if not route.startswith("FW-020 "):
            continue
        path = tests / "harness/contract/v1/vectors" / (source + ".json")
        case = next(c for c in json.loads(path.read_bytes())["vectors"] if c["id"] == name)
        assert case["direction"] == "S->D" and "state" not in case["preconditions"]
        for item, expected in zip(case["input"], case["expected"], strict=True):
            if "hex" in item:
                header = bytes.fromhex(item["hex"])
                message = {"type": "upload", "stream": int.from_bytes(header[4:8]), "turn": 1}
            else:
                message = json.loads(item["text"])
                assert message["sid"] == "s1"
            print(name, item["from"], message["type"], message["turn"], message.get("stream", 0),
                  message.get("mode", "-"), message.get("reason", "-"), message.get("packets", 0),
                  message.get("samples", 0), int(message.get("final", False)), int(bool(message.get("text"))),
                  message.get("outcome", "-"), message.get("next", "-"), expected["result"],
                  expected.get("close", 0), file=output)
