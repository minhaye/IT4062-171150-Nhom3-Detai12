# M4 Server Backpressure Evidence

**Scope:** Server-only TCP backpressure/fairness checks with localhost mock
Controller/Vehicle peers speaking real VCTL v0.4 frames. This is not hardware,
Vehicle Agent, Simulated Backend or full M4 evidence.

**Baseline:** branch `feature/server-auth-pair`, commit `4f6aa52`
(`test(server): verify 16 active mock pairs and routing isolation`).

## Command

```text
python3 tests/test_routing_backpressure_tcp.py build/bin/vctl-routing-server
make test-routing-backpressure
bash scripts/dev/vctl.sh test
```

The focused target is **not** included in `make test` or the required stable CI
gate; invoke it separately. The optional CI job runs only on `workflow_dispatch`.
`bash scripts/dev/vctl.sh test` runs stable regression, not this stress target.
The focused target runs one helper regression
suite (9 tests) and three TCP integration cases. It prints five `PASS` lines:
one helper result, three integration results, and one summary. These are not
five independent test suites. Assertions, malformed/truncated output, unexpected
messages, and closure deadline expiry cause a non-zero exit.

## Verified outcomes

| Case | Observed result |
|---|---|
| Burst of 16 `VEHICLE_STATUS` events | PASS observed: all 16 delivered; pair still routes `CONTROL_STATE`/receipt. This does not establish 16 simultaneously queued events. |
| Burst of 17 required events to a Controller delaying reads | PASS observed: only that Controller connection closes; its Vehicle gets `PEER_STATUS(OFFLINE, CONNECTION_FAILED)`; second pair continues routing. Queue pressure depends on RX/TX scheduling. |
| Burst of 17 `STOP` events to a Vehicle delaying reads | PASS observed: only that Vehicle connection closes; Controller gets `PEER_STATUS(OFFLINE, CONNECTION_FAILED)`; second pair continues routing. Queue pressure depends on RX/TX scheduling. |
| `CONTROL_STATE` unsent then `STOP` in the same input burst | PASS: Vehicle receives `STOP` first, no unsent control is emitted; a later control is still routed and receipted |
| Unrelated pair after one destination is failed | PASS: control + receipt still work on the healthy pair |

Historical, before the review follow-up: temporarily raising the Server event bound
from 16 to 100 makes the focused test fail with
`connection vẫn mở sau khi vượt giới hạn event queue` (exit code 1). The source
was restored afterwards. That run used the old closure helper; its log is retained
as historical evidence, not as a new mutation test of the revised helper. Production
Server source is unchanged by the follow-up.

## Closure assertion and TCP assumptions

The revised closure check accepts only `recv() == b''` at a frame boundary.
Only an ordered prefix of the exact expected status/STOP frames may precede EOF;
bad magic/version/length, truncated header/payload, unexpected messages (including
`ERROR`), extra frames, socket errors and resets fail. One monotonic deadline
covers the entire operation; every read uses only the remaining time, and the
allowed frame count and per-frame reads are bounded. The prior socket timeout is
restored. Nine helper regression tests include real local socket EOF/truncation
checks and a fake-clock trickle test; these are not evidence of Server partial TX.

One `sendall()` does **not** guarantee one `recv()`. The burst scenarios expect
the Server to process enough RX before flushing the destination. Different TCP
segmentation or event-loop scheduling can drain the queue before overflow, or
send control before STOP is processed. Such a run fails rather than being silently
retried or counted as PASS. Current observations are local regression evidence,
not a deterministic cross-kernel queue-overflow guarantee. Peers delay reads only
until the closure check begins; kernel TX blocking/EAGAIN is not established.

## Not tested

| Gap | Reason |
|---|---|
| `STOP` arriving while a `CONTROL_STATE` frame is already partially sent | NOT TESTED: no deterministic short-write setup or positive partial-TX observation. A control frame is only 16 bytes. |
| 1000 ms `send()` no-progress TX stall | NOT TESTED: no confirmed EAGAIN, stalled current frame or progress-reset timing. The app queue limit does not bound cumulative bytes in the TCP buffers. |
| Fairness under many simultaneous slow peers / CPU busy-loop measurement | NOT TESTED: healthy 16-pair regression is not many-slow-peer fairness evidence. |
| Hardware or real Vehicle Agent SAFE behavior | NOT TESTED: out of scope; this task is Server TCP only. |
