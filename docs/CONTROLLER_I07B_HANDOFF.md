# I-07B — Controller nominal 50 ms publication cadence

Engineering handoff for independent ChatGPT review, not a wire/API change or
realtime certification. Changes remain uncommitted; no push, PR or merge.

## Provenance and scope

- Freshly fetched `origin/main`, base and HEAD:
  `cdb88218340edd4256960eb7279a4fa0aa31c309` (PR #16 merge).
  `git merge-base --is-ancestor 08d98fd05e3211d4970c965c92eaeb537ce14bd9 origin/main`
  exited 0, confirming I-06B ancestry.
- Branch: `fix/controller-i07b-cadence`.
- Isolated worktree: `/home/minh/IT4062/i07b-controller-worktree`.
- Original project and all six previous worktrees were clean. No original source,
  branch HEAD, index or worktree was reset, rebased, merged, stashed or overwritten.
  Fetch only updates shared remote metadata; the new branch/worktree is deliberate.
- Only three Controller-private production files change: `src/controller/main.cpp`,
  `src/controller/state_machine.hpp`, `src/controller/tx_scheduler.hpp`.
  Tests: `tests/test_controller.cpp`, `tests/test_controller_i07b_loop.cpp`,
  `tests/test_controller_i07b_cadence.py`. This document is the seventh path.
- Server, Agent, backend, shared transport/codec/parser, Makefile, public headers
  and frozen contracts are unchanged. Existing I-07A audit source is unchanged.

## Diagnosis, before correction

I-07A evidence was available at `/tmp/opencode/i07a-20261112-audit/evidence/`.
Its production functional P01–P07 results do not certify cadence. Its reported
3500 traced intervals (median 72.971 ms, mean 63.320 ms) motivated investigation,
but are not the sole basis for this correction. Fresh baseline runs below use
executables built in this worktree before any production edit.

The old loop already used `steady_clock`, but did not calculate a publication
deadline for `poll`: every wait was 25 ms, regardless of the remaining time.
An unrelated telemetry/stdin wake could change that poll phase. Publication was
checked at loop entry, at most once, only with empty TX; successful enqueue then
assigned `last_publish_time = now`, permanently accumulating wake-up lateness.
Elapsed-millisecond truncation did not cause early publication, but neither it
nor the 25 ms cap prevented systematic extra waits.

The deterministic fixture includes the **actual production main.cpp**, shared
codec/parser/transport, and linker-only fake clock/connect/poll/read/recv/send
seams. No duplicate event-loop model: at fake time 37 ms a socket wake shifts the
old next publication from nominal 50 ms to **62 ms**. Command
`build/tests-i07b-loop-baseline diagnose` exited 0 and reports the reproduction.
The untraced real Controller/mock-receiver run also exhibits the slowdown, so
the defect is not inferred solely from strace or general Linux jitter.

Required-event TX and partial frames correctly suppress new controls in the old
code; they are not the diagnosed normal-operation cause. Neither baseline nor
revised loop waits for a per-control ACK. Receiving telemetry never constitutes
human activity. STOP/UNSTOP and lifecycle RX retain their existing processing
order and retirement policy.

## Minimal correction and invariants

`ControllerPublicationSchedule` keeps one optional absolute steady-clock deadline:

1. A newly observed PUBLISHING episode schedules its first snapshot 50 ms later.
   Previously the first snapshot depended on time since process startup. Matching
   explicit UNSTOP OK and a **new valid committed set** remain prerequisites.
2. A due slot advances by whole 50 ms periods to the first strictly future slot,
   in constant work. Late wake-ups do not re-anchor to `now`, loop over missed
   frames, or generate an accumulated FIFO. There is at most one sampled control
   per pass. A late send can be followed by a shorter interval to the next nominal
   slot; this is phase preservation, not replay of missed samples or a hard minimum
   inter-send guarantee.
3. Every wait is the minimum of the 25 ms existing service cap, the publication
   deadline, and active auth/operator-idle/full-local-TX UNSTOP deadlines. Positive
   sub-ms remainders round **up** to 1 ms, avoiding timer-induced busy spinning.
4. Busy TX skips sampling/sequence allocation for that slot, advances the deadline,
   and keeps the unchanged bounded current cursor plus required-event FIFO. The
   state machine remains the single latest desired snapshot. No stale-control FIFO
   is added. Already-partial frames finish or the session retires, unchanged.
5. STOP/OFFLINE disable publication and neutralize desired state as before.
   Inactive schedule state is cleared on the next loop entry. ONLINE alone cannot
   arm or replay anything. A fresh publishing episode gets a fresh deadline; a
   Vehicle-only reconnect does **not** reset the Controller command counter.

`next_timeout_deadline()` is a read-only private view of existing timers, not a
new expiry policy. Existing timeout checks still precede input/RX/TX dispatch;
UNSTOP correlation and its clock sample **after final send** are unchanged.
All three commands still use one strictly increasing no-wrap sequence. Valid
Enter-committed human commands still own operator-idle timing; publication,
successful sends, invalid/partial input, status and telemetry do not refresh it.
The current CLI still exits on terminal Controller-session failure rather than
automatically reconnecting.

## Reproduction and evidence conventions

All commands run from the isolated worktree. Every command record in exported
`evidence/*.json` includes exact argv, cwd, exit status and elapsed time; matching
`.stdout.txt`/`.stderr.txt` files retain actual output, including failures.
Builds use `CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g'`.
Compiler/tool/kernel versions are in `evidence/provenance.json`.

The new deterministic loop fixture is separately invocable without editing the
shared Makefile:

```sh
g++ -Iinclude -I. -std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g \
  tests/test_controller_i07b_loop.cpp src/common/protocol.cpp \
  src/common/frame_parser.cpp src/common/transport.cpp \
  -Wl,--wrap=poll,--wrap=read,--wrap=recv,--wrap=send,--wrap=connect,--wrap=getsockopt,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv \
  -o build/tests-i07b-loop
build/tests-i07b-loop normal
build/tests-i07b-loop late
build/tests-i07b-loop blocked
build/tests-i07b-loop idle
```

The baseline `diagnose` mode is specifically for pre-correction source; do not
expect it to pass on the corrected main. New scheduler/state tests are included
in existing `make test-controller` / `make test`; wall-clock timing is **not** a
required CI performance assertion.

Real executable observational cadence:

```sh
python3 tests/test_controller_i07b_cadence.py build/bin/vctl-controller FRESH_OUTPUT
python3 tests/test_controller_i07b_cadence.py build/bin/vctl-controller FRESH_OUTPUT --trace
python3 tests/test_controller_i06b_e2e.py FRESH_OUTPUT
python3 evidence/audit_16pairs.py "$PWD" FRESH_OUTPUT
```

The last command refers to the **exported** unchanged I-07A script, not a new
repository path. Its fixed `source_sha` field denotes the base commit, not the
uncommitted revised tree; binary/source hashes and cumulative patch identify the
actual tested revision. The same original script drove fresh baseline and revised
16-production-pair runs. No assertion or audit source was altered.

### Observation boundaries

- Minimal-overhead run: real uninstrumented Controller, Python **mock Server**, no
  real Agent/backend. Full-frame receiver times use `time.monotonic_ns`, not
  Controller-internal deadline/send times. Occasional empty stdin lines and 10 Hz
  telemetry deliberately exercise unrelated wake-ups. Input stays open and output
  is drained. Receiver scheduling, TCP batching and transfer latency add uncertainty.
- Comparable traced run: identical workload, with strace observing send/recv/poll.
  Syscall-entry epoch stamps are not send completion or internal deadlines and can
  be affected by tracing, wall-clock adjustment, OS scheduling and process load.
- Production one-pair E2E and 16-pair audit use real same-tree Controller, Server,
  Agent and production logical Simulated Backend. No Python VCTL peer or proxy is
  substituted. These observers trace Controllers (and Agents in the 16-pair run).
- Distributions exclude STOP/UNSTOP-separated publishing-episode gaps and include
  every adjacent observed control within each episode. No timing outlier is removed.
- Credentials/raw authentication traces stay private and are removed. Export has
  sanitized decoded observations, genuine process logs, source/binary hashes and
  commands, not credential files or raw auth traffic.

## Failures retained

The initial new blocked-loop fixture assertion expected a send at 237 ms and
exited **-6 (SIGABRT)**. A separately logged line-buffered diagnostic also exited
-6 and exposed actual fake-clock sends `50 225 250 300 350 400`. The mock polls
200→225 before the scripted RX at237; its own blocked-writability check resumes
at the next poll entry. The expectation was corrected to225 with an explanatory
comment. This was a new fixture expectation error, **not** a production repair,
weakened safety assertion or hidden successful retry. Both original failure logs
are in `loop-blocked.*` and `blocked-fixture-diagnostic.*`. Final verification is
recorded separately below.

## Actual final verification

All final commands below exited **0**. Command names identify exported evidence
prefixes, not just printed PASS lines. Earlier fixture failures remain above.

| Exact command (Make commands use strict CXXFLAGS above) | Evidence prefix | Result |
|---|---|---|
| `make controller` | `strict-controller` | Revised production compilation, no warnings |
| `make server` | `strict-server` | Reuses strict same-tree baseline build |
| `make vehicle` | `strict-vehicle` | Reuses strict same-tree baseline build |
| `make all` | `strict-all` | All remaining outputs compiled strictly, no warnings |
| `make test-controller` | `strict-test-controller` | 38/38 scoped unit functions |
| `make test` | `strict-test` | Complete stable project regression, including Controller |
| `make api-check` | `strict-api-check` | Shared declarations compile; not runtime proof |
| `make build/tests/controller_i05e_cli_fixture` | `strict-build-tests-controller_i05e_cli_fixture` | Strict separately named test-only fixture |
| `python3 tests/test_controller_i05b_cli.py build/bin/vctl-controller` | `cli-i05b` | Mock-Server CLI regression |
| `python3 tests/test_controller_i05c_cli.py build/bin/vctl-controller` | `cli-i05c` | Mock-Server CLI regression |
| `python3 tests/test_controller_i05d_cli.py build/bin/vctl-controller` | `cli-i05d` | Mock-Server CLI regression |
| `python3 tests/test_controller_i05e_cli.py build/tests/controller_i05e_cli_fixture build/bin/vctl-controller` | `cli-i05e` | Boundary fixture + production CLI regression |
| Actual-loop fixture build and four commands shown above | `revised-loop-build-2`, `loop-*-final` | Normal/late/blocked/idle deterministic cases |

Production source was not edited between baseline and revised runs except the
three scoped files. Baseline `make -j2 ... controller server vehicle` actually
compiled all three from this tree (`baseline-build`, exit0). Server and Agent
binary hashes stayed identical across phases; Controller hash changed:

```text
baseline Controller 23673278c6bb18eb9468304ae88380676030e477b99483e05e6b27bfef73001f
revised Controller  d2bdc0130c6e2246864ad864030fc7f08c741b64ed18991730b1c17b8f05463b
Server              b21221ade502f1ba4ba3ebf715c8ebea528c4faa2a3c158cfe886ab97831990f
Vehicle Agent       d1d79232bc791f0f485923f7ad767f02a2806fec491847683569bf2d97d2fbb4
```

### Required test mapping

| ID | Actual evidence / result |
|---|---|
| T01 | Existing C03/C08/C07-E and one-pair E02/E03: no controls until explicit matched OK plus fresh valid set; PASS |
| T02 | New nominal-deadline test: 20 exact50ms slots and actual-main normal fixture sends50,100,…400; PASS |
| T03 | New1001-wakeup checks, actual-main RX37/stdin137/RX237/stdin337 fixture, before50→62 and revised50; PASS |
| T04 | Actual-main wake187 samples once then200,250,…; new24h-late/10000-repeat test has no missed-slot replay; PASS |
| T05 | New10000 blocked slots allocate only one control; actual-main blocked fixture; existing every-byte partial-frame and bounded required-event tests; PASS |
| T06 | Existing I05B zero-byte STOP cancellation and I05D OFFLINE retirement/partial-boundary tests, plus real E04/E06; PASS |
| T07 | Existing exact idle/UNSTOP full-TX/correlation/sequence-exhaustion tests plus nearest-deadline test and I05C/E CLI suites; PASS |
| T08 | I05D/E unit tests, I05D CLI and real E06 Vehicle replacement with surviving Controller counter; PASS |
| T09 | Actual-main STOPPED fixture: no controls, positive waits, fewer than30 polls in401 fake ms; 10000 inactive schedule checks; PASS within open-input/no-ready-work scope |

### Fresh real-executable distributions

All values below are milliseconds. `n` counts intervals, not frames. These are
observations, **not** performance pass/fail thresholds. Exact unrounded data,
per-endpoint distributions and input hashes: `evidence/cadence-analysis.json`.

| Workload / observation | Phase | n | min | median | mean | max |
|---|---|---:|---:|---:|---:|---:|
| Real Controller / mock receiver, untraced | baseline | 121 | 50.223 | 74.646 | 66.013 | 75.081 |
| Same, untraced | revised | 158 | 48.971 | 50.173 | 50.000 | 50.776 |
| Real Controller / mock receiver, traced | baseline | 120 | 50.910 | 74.063 | 66.568 | 77.627 |
| Same, traced | revised | 158 | 48.645 | 50.059 | 50.001 | 51.206 |
| Real one-pair production E2E / Controller send syscall | baseline | 44 | 50.185 | 73.360 | 65.692 | 75.365 |
| Same production E2E | revised | 57 | 48.036 | 49.908 | 49.978 | 52.314 |
| Real16 production pairs / Controller send syscalls | baseline | 3510 | 49.545 | 72.550 | 63.235 | 78.393 |
| Same16 production pairs | revised | 4440 | 45.364 | 50.016 | 50.002 | 54.400 |

Both one-pair commands (`baseline-e2e-command`, `revised-e2e-command`) exited0:
E01–E06 individually PASS, no admitted/unexpected Server ERROR in either run.
Both16-pair commands (`baseline-16pair-command`, `revised-16pair-command`)
exited0: P01–P07 individually PASS,16 real Controllers +16 real Agents/in-process
production minimal Simulated Backends,32 authenticated Server TCP sessions.
Own control/receipt/accepted telemetry correlation, STOP isolation, bounded10s
stability, selected Vehicle retirement/replacement and process cleanup passed.
No Server ERROR or cross-pair control was observed in either fresh audit.
All owned application/wrapper processes exited0, with none left running;
private credentials and raw traces were removed, as recorded by each audit.

Each phase used one planned run of each workload, not retries-until-green. The
eight-second mock workload and bounded production audits are not sustained
benchmark/load certification. The different interval counts follow the changed
publication rate over comparable bounded durations, not selective filtering.

## Remaining limits and M4 work

General-purpose Linux does **not** guarantee hard realtime scheduling or exact
50.000 ms intervals. This change removes avoidable poll-slot quantization and
deadline drift; it cannot bound OS delay, console blocking, kernel TCP backlog,
network age, already-accepted stale bytes, or Vehicle/backend acceptance latency.
No hard realtime, physical movement, hardware safety or full milestone completion
is claimed. No packages were installed.

The idle/STOPPED no-spin test covers no-ready-work with open stdin/socket, and the
new deadline computation. Persistent descriptor readiness is not a timer deadline:
the inherited CLI's closed-stdin HUP/EOF handling and blocking console writes are
not hardened by this scoped cadence change. Sustained stdin/RX/output saturation,
cross-VM impairment, hardware and realtime certification are NOT TESTED.

Remaining M4 work: slow peers and mixed-load fairness, deterministic Server
partial-TX/TX-stall/backpressure coverage, sustained resource/connection churn,
controlled network delays, and full acceptance beyond this bounded 16-pair run.
No receipt-barrier, STOP, queue-bound or VehicleSafety invariant is weakened to
close that separate work. VCTL's delayed-UNSTOP/recovery risk remains unchanged.
