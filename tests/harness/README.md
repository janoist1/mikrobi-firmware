# FW-050 host harness

Build the host preset, then run `.venv/bin/ctest --test-dir build/host-debug -R '^harness::'`.
The [scenario tests](../FW-050/scenario_test.cpp) show the script vocabulary. Each script owns
one synthetic robot. Time advances only on explicit advances and scripted I/O. The radio
uses the FW-061 BLE peer. The seed picks the side of the peer effect on which the link drops.
The slow writer is a delayed GATT write. No network listener or hardware is needed.

## Run a device adapter

Use `run_model<Turn, SessionAdapter>(seed, steps)` in a doctest case. The other machines
are `Resume` and `Release`. Implement one synchronous `step(input, Port&)` returning the
machine's observable state. Bind the real outbound ports to the supplied observer during
each step. Report every attempted handoff in order, even a failed or repeated handoff.
Drain ready callbacks before returning. Keep no references to the observer. The adapter
owns its clock and any deferred work. See the [two reconnect subjects](../FW-050/subjects.cpp).

The attempt fields following the effect are turn and stream for media, turn for a fence
or cancel, turn and latest accepted playout stream for an acknowledgement, previous
session and settled turn for hello, slot for stage/select/valid and selection and outcome
for persistence. Zero indicates an absent optional ID. The models consume local intents,
callbacks and peer events at the lifecycle boundary. Codec bytes, authentication and
manifest validation belong to their respective components.

A failure gives the seed and first failing one-based step. Replay with that step as the
length. Extra pump and callback probes after a cancel belong to the triggering step.
The register of [first-party fixtures](contract/lock.json) pins the two unchanged FW-002
registry files in place. The build projects PR-016 release cases to text in the preset
directory. Expected phases and outcomes come directly from the server vectors.

## Offline diagnostics

From the repository root, `.venv/bin/python -m tools.bench` emits one synthetic device
array for `python -m tools.compare report FILE --legacy --interval wake_to_first_uplink`.
Only the simulation is supported. To exercise manual authorization, supply a regular
JSON target file and repeat its public operator alias with
`--capture --target FILE.json --operator-token N`. [The bench tests](../quality/test_bench.py)
show the synthetic target fields and refusal cases. This cannot authorize a live window.
