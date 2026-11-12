# I-08B — Server TX no-progress accounting

## Outcome and scope

The zero-byte snapshot-replacement stall defect is fixed in the private Server
runtime. The requested strict build/regression commands, focused deterministic
tests, genuine three-executable E2E and bounded four-production-pair smoke exited
0. This is **not** evidence of actual kernel TCP send blockage or full M4 completion.
Independent ChatGPT/team review is still required. No commit, push, PR or merge.

- Freshly fetched and verified base: `0f026de52f8356ff8c0af92b3f90884da5de768e`.
  `git fetch origin` exited 0; main had not advanced from the audited revision.
- Worktree: `/home/minh/IT4062/i08b-server-worktree`.
- Branch: `fix/server-i08b-tx-stall`; HEAD remains the exact base, changes uncommitted.
- Original checkout: `/home/minh/IT4062/project`, branch
  `feature/simulated-backend-minimal`, HEAD
  `fde3fc0815b59c67aa6c4342ccab7060326bcb01`; not modified.
- Changed paths: `src/server/runtime/routing_listener.cpp`,
  `tests/test_routing_io_faults.cpp`, this document. No Makefile, shared header,
  common transport, Controller, Vehicle, backend or frozen contract changes.

## Original B05 reproduction and root cause

Read the supplied `IT4062-I-08A-independent.zip`. Its temporary fixture was
relocated to this worktree **before** changing production code and strictly built
against the exact base. Build exited 0; fixture exited **1**. With all destination
sends fault-injected to return EAGAIN:

| Destination | Replacement | Original observation | Fixed observation |
|---|---|---|---|
| Vehicle / CONTROL_STATE | None | Close at 1000 ms | Close at 1000 ms |
| Vehicle / CONTROL_STATE | Every 100 ms | Still open at 2000 ms | Close at 1000 ms |
| Controller / TELEMETRY | None | Close at 1000 ms | Close at 1000 ms |
| Controller / TELEMETRY | Every 100 ms | Still open at 2000 ms | Close at 1000 ms |

All rows sent zero target bytes; an unrelated pair routed exact controls and
matching receipts on every live tick. These are actual private production
scheduler tests using AF_UNIX socketpairs, a fake monotonic clock and GNU linker
syscall seams, **not kernel saturation** or a second scheduler implementation.

`sync_zero_byte_tx()` correctly discarded superseded unsent snapshots, but
`choose_next()` reset `tx_progress` whenever it encoded/selected another frame.
This incorrectly treated selection as byte progress. The separate successful-send
reset in `flush()` was already correct.

## Timer accounting change

`tx_progress` is now optional: absence means no sendable TX episode is active.
`update_tx_episode()` starts the clock when required work, a selected control or
telemetry first becomes pending, preserves it while work remains, and clears it
when work drains or is retired without remaining sendable work. A control queued
behind an outstanding receipt is not yet sendable TX; its episode starts when a
matching receipt promotes it to Selected, unless other TX is already pending.

- Selection/encoding never resets the clock. Offset-zero replacement, required
  event supersession and STOP retain the ongoing deadline.
- Genuine positive successful send progress still resets the clock.
- Drain detection runs after each successful send, including the fourth/final
  budget slot, so an idle gap cannot contaminate a later independent episode.
- Deadlines cover all pending sendable work, including before first selection,
  using the same `TX_STALL_TIMEOUT = 1000ms` and monotonic clock.
- Partial-frame completion, STOP/event/lifecycle order, one-control receipt
  barrier, 500 ms receipt timer from full local TX, queue bound16, snapshot
  coalescing, per-turn budgets and poll-interest construction are unchanged.

## Deterministic regression coverage

New tests extend the existing `test_routing_io_faults.cpp` infrastructure without
weakening assertions. Existing F02/F03/F04 assertions are retained.

| Requested cases | Evidence |
|---|---|
| A–F | Both destination roles, no replacement / replacement every100 ms; zero stream bytes; alive at999 ms, closed/ownership released/actual EOF at1000 ms, ordered OFFLINE to counterpart. |
| G | Start at zero bytes, one actual byte at999 ms; new snapshots cannot replace that partial frame; alive through1998 ms and retires at1999 ms, both roles. Existing partial-progress reset test also retained. |
| H | One or exactly four frames completely drain; five-second idle gap without intervening deadline/flush; later independent pending work is not immediately expired and closes at its own1000 ms, not1000 ms after delayed selection. |
| I | Existing F03 STOP at every control offset0..15, F04 partial control+STOP, F02 telemetry offsets1..19; exact serialized bytes preserve partial frames or safely close. |
| J | New STOP/VehicleStatus supersession at999 ms cannot restart the timer; existing required-event priority, current+16 FIFO and17th overflow assertions retained. |
| K | Healthy pair makes verified progress during every live stall tick and after retirement. Existing actual production poll-loop fixtures retain16 mock pairs,14 healthy pairs,1601 busy-ready turns, minimum540 controls per healthy pair and fd4→4, for slow Vehicle and slow Controller. |
| L | Existing receipt499/500/501 ms, missing/stray/mismatched receipts, retirement offsets0..15, replacement WAITING, OFFLINE→ONLINE, generation/fd reuse and canceled UNSTOP suites retained. |

Negative control: new tests were run with unchanged base production code.
`make test-server-io-faults` exited **2** (test binary reported exit1): both
replacement cases, required-event supersession and delayed first selection failed;
no-replacement controls and pre-existing tests passed. Full failure output is
retained in `evidence/negative-original-regressions.log` and its exact argv/exit
record. After the fix, focused tests passed, then passed another10 complete runs.
The original B05 diagnostic was also rerun after adapting only optional timestamp
dereferencing; build and all four scenarios exited0.

## Exact build/test outcomes

Every Make invocation below used the exact prefix:

```sh
make 'CXXFLAGS=-std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -g'
```

| Appended target | Exit | Evidence log |
|---|---:|---|
| `api-check` | 0 | `evidence/make-api-check.log` |
| `server` | 0 | `evidence/make-server.log` |
| `controller` | 0 | `evidence/make-controller.log` |
| `vehicle` | 0 | `evidence/make-vehicle.log` |
| `all` | 0 | `evidence/make-all.log` |
| `test` | 0 | `evidence/make-test.log` |
| `test-server-io-faults` | 0 | `evidence/make-test-server-io-faults.log` |
| `test-routing-backpressure` | 0 | `evidence/make-test-routing-backpressure.log` |

Makefile/CI were inspected first. Builds started in the new worktree without
existing build outputs; strict flags are present in compiler commands. The
backpressure result is one scheduling-sensitive observational run, not a required
stable CI guarantee. Its9 closure helper checks and3 mock TCP cases are not five
independent suites. Baseline API-check is declarations only, not runtime proof.

Additional exact commands (cwd is the worktree):

```sh
env TMPDIR=/tmp/opencode python3 tests/test_controller_i06b_e2e.py /tmp/opencode/i08b-evidence/production-e2e
python3 /tmp/opencode/i08b-evidence/production_pairs.py /tmp/opencode/i08b-evidence/production-four-pairs
python3 -c 'import subprocess; [subprocess.run(["./build/tests/test_routing_io_faults"], check=True) for _ in range(10)]'
```

All three exited0. Exact argv, cwd, elapsed time and exit status for every recorded
build/test are in sibling evidence JSON files; stdout/stderr are in full logs.
`run.py` is the external recording helper, not a production source change.

### Production observations, explicitly separate from injected tests

- Existing genuine Server + Controller CLI + Agent with production logical
  Simulated Backend: E01–E06 passed (authentication/readiness, deliberate UNSTOP,
  fresh accepted control/telemetry, STOP/neutral, operator idle, Vehicle retirement
  and replacement with no replay). Sanitized trace observations show zero accepted
  retirement ERRORs in this run. No mock/proxy speaks VCTL in this orchestration.
- Bounded four-pair smoke: one Server, four production Controllers, four production
  Agents. Distinct per-pair axes were accepted and returned in telemetry. After
  Vehicle1 retired gracefully, pairs2/3/4 accepted fresh distinct input; applied
  correlations advanced16→32,12→29,10→26. All9 process exit codes were0. This proves
  scoped continued functionality after retirement, **not actual stalled-peer TCP
  fairness**. Server fd observations12→11 are samples, not a soak/leak proof.
- Fresh credentials and raw auth/syscall traces stayed in private temporary
  directories and were removed. Only nonsecret logs/decoded observations and
  executable hashes are exported. No process was SIGSTOP-suspended.

## Residual risks and NOT TESTED

- Actual kernel EAGAIN/partial send caused by TCP saturation: **NOT TESTED**.
  Forced EAGAIN/short sends are controlled test seams only.
- Many simultaneously slow production peers,16 genuine production pairs,
  cross-host impairment, long soak, CPU/RSS trend and proportional fair-share
  latency: **NOT TESTED**. Four production pairs and16 fixture/mock pairs must
  not be conflated.
- Existing fixed50 ms poll timeout is unchanged. Exact fake-clock1000 ms checks
  do not promise an OS scheduler wakeup or hard realtime retirement at that wall
  time. Nearest-deadline polling is a separate known M4 limitation.
- A peer making tiny positive progress may legitimately retain a partial frame
  longer; no absolute frame-age or delivery guarantee was introduced.
- Hardware/ESP32/UART, physical movement/watchdog, simulation physics/visualizer
  and functional-safety certification: **NOT TESTED**. Production backend evidence
  here concerns logical accepted setpoints only.
- VCTL delayed-UNSTOP/no-rearm-token/no-sender-time risk and lack of TLS remain
  unchanged. Vehicle local SAFE mechanisms remain independent of Server timeout.

## Review artifact

`/home/minh/IT4062/host-file/IT4062-I-08B.zip` contains `report.md`, this document,
the complete base-relative `changes.patch` (including this new file),
`git-status.txt`, full evidence and `SHA256SUMS.txt`. Package validation records
diff whitespace, exact three-file inventory, clean-base patch applicability and
byte equality after application, original branch/worktree HEAD/status preservation,
process cleanup, no credential/raw-trace artifacts, ZIP CRC and manifest checks.
No original branch/worktree was reset, rebased, stashed, merged or overwritten.
Stop after packaging for ChatGPT review; do not treat this handoff as merge approval.
