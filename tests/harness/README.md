# FW-050 host harness

Build the host preset, then run `.venv/bin/ctest --test-dir build/host-debug -R '^harness::'`.
The [scenario tests](../FW-050/scenario_test.cpp) show the script vocabulary. Each script owns
one synthetic robot. Time advances only on explicit advances and scripted I/O. The radio
uses the FW-061 BLE peer. The seed picks the side of the peer effect on which the link drops.
The slow writer is a delayed GATT write. A poll one microsecond before readiness or
expiry checks that the buffer is still on loan. No network listener or hardware is needed.

Capture and BLE share one stepped monotonic clock per boot. `wraps` counts decreases
between scripted 32-bit sample counters. `missed` counts whole eight-frame blocks
between those inputs using `hal::counter_delta`. These check the harness's unwrapping
and gap arithmetic. The capture fake receives the resulting positions and checks buffer
ownership. Neither counter measures actual I2S loss.

## Run a device adapter

Turn and Resume adapters must pass both `run_model<Machine, Adapter>(seed, steps)`
and the frozen vector replay in doctest.
Include [model/replay.hpp](model/replay.hpp) and call
`harness::replay_turns<Adapter>(TURN_VECTORS)` or
`harness::replay_resume<Adapter>(RESUME_VECTORS)` with the projected file path.
The replay needs a default-constructible adapter. A Turn adapter is also assignable and
has a public `result`. A Resume adapter has a second `step(HelloAck, Port&)`.

Implement one synchronous `step(input, Port&)` returning the
machine's observable state. Bind the real outbound ports to the supplied observer during
each step. Report every attempted handoff in order, even a failed or repeated handoff.
Drain ready callbacks before returning. Keep no references to the observer. The adapter
owns its clock and any deferred work. See [TurnDevice](../FW-050/turn_devices.cpp),
[LedgerTurn](../FW-050/ledger.cpp) and the [reconnect and release subjects](../FW-050/subjects.cpp).

The attempt fields following the effect are turn and stream for media, turn for a fence
or cancel, turn and latest accepted playout stream for an acknowledgement, previous
session and settled turn for hello, slot for stage/select/valid and selection and outcome
for persistence (`selected_mark` precedes the slot request). The last field records
played samples. `progress` reports partial playout and `playout` reports a drain.
Zero indicates an absent optional ID. Turn compares phase, IDs (including the local
capture token) and attempts. Each direction has its own stream high-water mark.
The models consume local intents, callbacks and peer events at the lifecycle boundary.
Codec bytes, authentication and manifest validation belong to their respective components.

A failure prints the seed, first failing one-based step, input, both states and both
attempt traces. Replay with that step as the length. Extra pump and callback probes
after a cancel belong to the triggering step.

## Frozen vectors

The [coverage table](../FW-050/coverage.json) gives the source, ID and machine or
exclusion reason for each S→D vector. The digest test checks the table against all
eight files. The [lock](contract/lock.json) pins each file and the two FW-002
registries.

The build projects the inputs and expected results separately into the preset
directory. Both subjects and the oracle see the same inputs. Turn replay checks
the disposition, close number and ordered effects, including cancellations and
withdrawals. A local `start` precedes each committed open. Setup reaches the
specified phase and ID marks through ordinary actions. Packet replay observes
stream ownership and delivery, without decoding payloads or counting samples.
Resume replay uses the `hello_ack` cases from `hello.json` after profile selection.
The resume record lookup vectors run in the opposite direction on the server.
Release replay preserves server actions and passes local image and compatibility
checks separately.

## Offline diagnostics

From the repository root, `.venv/bin/python -m tools.bench` emits one synthetic device
array for `python -m tools.compare report FILE --legacy --interval wake_to_first_uplink`.
Only the simulation is supported. To exercise manual authorization, supply a regular
JSON target file and repeat its public operator alias with
`--capture --target FILE.json --operator-token N`. [The bench tests](../quality/test_bench.py)
show the synthetic target fields and refusal cases. This cannot authorize a live window.
