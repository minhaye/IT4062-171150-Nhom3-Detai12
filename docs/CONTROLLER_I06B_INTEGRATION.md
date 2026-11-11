# I-06B — Production Controller integration into current main

Engineering handoff for independent ChatGPT review, **not a new wire contract**.
R1's historical HOLD and failed run are preserved below. **R2** corrects the
review-adjudicated offline-race assertion; its verification is reported separately.
**R2 scoped result: PASS** — deterministic verifier, strict regression and all
five planned production E2E runs passed. Independent review/adoption remains open.
The owner authorized isolated integration without external developer approval.
No joint historical approval, commit, push, PR or merge is asserted.

## Exact provenance and isolation

- Fresh `git fetch origin` exited 0 without output. Verified `origin/main` and
  integration HEAD/base: `21be6d089d84a2155ccc1aaf6b03292790ec71fe`.
- Reviewed, committed Controller source:
  `e2b326e1fe68b56ee339c10e576e47ae9b3fb921` (I-05E).
  Fetched `origin/feature/controller-i05e-sequence-exhaustion` matched exactly;
  no advanced remote Controller revision needed investigation/adoption.
- Worktree: `/home/minh/IT4062/i06b-integration-worktree`.
  Branch: `feature/controller-main-integration`, created at the exact main base.
  Neither target previously existed. HEAD remains at that base; integration is
  an **uncommitted working-tree patch**, not an integrated commit/release.
- Original project and I-05A/B/C/D/E worktrees were clean. Their HEADs, statuses,
  tracked diffs and untracked-file hashes were recorded for final comparison.
  Original local main was not advanced. Fetch updated remote metadata only.

Actual main contracts, shared headers, Makefile, workflow and Server/Agent
entrypoints were inspected before editing. Main and I-05E versions of the wire,
shared API, Controller/Server/integration contracts, engineering rules and public
headers are byte-identical. Main's newer Agent/backend specifications and code
remain authoritative. Historical pre-code wording is not implementation inventory.

## Port method and changed inventory

Selected committed blobs were copied using a path-restricted `git archive` of
**exact I-05E**, not another worktree's generated/dirty content. All 17 imported
files are byte-identical to I-05E; `evidence/ported-files.json` records SHA256s.
No merge/cherry-pick or historical whole-tree/Makefile replacement was used.

| Paths | Origin / purpose |
|---|---|
| `src/controller/command.hpp`, `hmac_sha256.hpp`, `main.cpp`, `state_machine.hpp`, `tx_scheduler.hpp` | Exact five I-05E production files, including private HMAC dependency; no Controller behavior changes |
| `tests/test_controller.cpp` | Exact 34-function I-05E scoped unit/negative regression suite |
| `tests/controller_sequence_fixture.hpp`, `tests/controller_i05e_cli_fixture.cpp` | Exact test-only exhaustion fixtures; no production CLI override |
| `tests/test_controller_i05b_cli.py`, `test_controller_i05c_cli.py`, `test_controller_i05d_cli.py`, `test_controller_i05e_cli.py` | Exact focused mock-Server process regression scripts and private imports |
| `docs/CONTROLLER_I05{A,B,C,D,E}_HANDOFF.md` | Exact historical provenance/repair/fixture notes; their earlier results and limitations are historical, not new I-06B evidence |
| `Makefile` | Additive production Controller/unit/fixture rules and help, all/test integration; retain every main target |
| `tests/test_controller_i06b_e2e.py` | New separately invoked bounded production-three-process localhost smoke; orchestration and read-only syscall observations only |
| `docs/CONTROLLER_I06B_INTEGRATION.md` | This current engineering handoff |

Total intended patch inventory: **20 paths** (19 additions, one modified Makefile).
The existing `.gitkeep` is retained. No Server, Vehicle Agent, VehicleSafety,
backend, common codec/transport/FrameParser, public header, wire or authoritative
contract is changed. No framing-only/test-only Server is imported as production.
Existing README/workflow inventory statements are left unchanged to avoid broad
onboarding edits; this note records this integration's current scope.

## Build integration and reproduction

- `make controller` builds `build/bin/vctl-controller` from exact I-05E main plus
  **current-main** `src/common/{protocol,frame_parser,transport}.cpp`.
- `make test-controller` builds/runs `build/tests/test_controller` (assertions must
  remain enabled). `-I.` is local to Controller test rules; main's global
  `CPPFLAGS` remains unchanged. All Controller private/public headers are explicit
  dependencies, including `tx_scheduler.hpp` and the test sequence fixture.
- `make all` additionally builds Controller and its unit test; `make test`
  additionally runs that unit suite. Existing Server/Agent/backend targets and
  dependencies are retained. Scheduling-sensitive CLI/E2E smokes remain separately
  invocable rather than silently entering stable CI.
- `make build/tests/controller_i05e_cli_fixture` builds only the separately named
  boundary test executable, never `build/bin/vctl-controller`.
- Main's default flags are preserved. Acceptance commands explicitly pass
  `CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g'` to verify strict
  actual compilation; Make does not otherwise detect changes in compiler flags.

Run from the integration root with an external, fresh evidence output directory.
Full argv/cwd, UTC timestamps, exit codes, stdout and stderr are exported under
`evidence/`. Original-run evidence is preserved under `evidence/prior/`; it used
`TMPDIR=/tmp/opencode`. That was a harness-environment choice, not a requirement
for this E2E test. Python bytecode generation is disabled during captured runs.

Portable reproduction (the output path must not already exist):

```sh
env -u TMPDIR -u TEMP -u TMP PYTHONDONTWRITEBYTECODE=1 \
  python3 tests/test_controller_i06b_e2e.py "$HOME/vctl-i06b-e2e-evidence-1"
```

The output directory is caller-selected; private test material uses standard
Python `tempfile` selection independently. A caller may set a valid `TMPDIR`,
but no OpenCode-specific temporary directory is required.

## Original I-06B results (historical evidence preserved)

Paths and command/sequence observations in the original-results sections below
describe the original package. Its evidence is now under `evidence/prior/`, and
its report/patch/handoff copies under `evidence/prior-package/`. The original
`/tmp/opencode` command paths are historical, not portable run instructions.

All commands below ran in this worktree. Compiler: g++ 13.3.0, Python 3.12.3.
Each Make row uses the exact additional argument
`CXXFLAGS=-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g`
(one argv element, as recorded in JSON); no flags were weakened.

| Command (strict CXXFLAGS as above) | Exit | Evidence / actual result |
|---|---:|---|
| `make check-toolchain` | 0 | `01-toolchain`: compiler identity and syntax probe |
| `make api-check` | 0 | `02-api-check`: syntax/type declarations only |
| `make controller` | 0 | `03-controller`: actual strict production compilation, empty stderr |
| `make server` | 0 | `04-server`: actual strict canonical routing compilation, empty stderr |
| `make vehicle` | 0 | `05-vehicle`: actual strict production Agent/backend compilation, empty stderr |
| `make all` | 0 | `06-all`: existing outputs/tests plus Controller, strict compiler commands, empty stderr |
| `make test-controller` | 0 | `07-test-controller`: all 34 scoped unit/negative functions |
| `make test` | 0 | `08-test`: complete main stable regression plus Controller; normal Python unittest progress on stderr, no compiler warnings |
| `make build/tests/controller_i05e_cli_fixture` | 0 | `09-fixture-build`: strict test-only boundary binary |

Separately invoked exact process regression commands, each **exit 0**:

```sh
python3 tests/test_controller_i05b_cli.py build/bin/vctl-controller
python3 tests/test_controller_i05c_cli.py build/bin/vctl-controller
python3 tests/test_controller_i05d_cli.py build/bin/vctl-controller
python3 tests/test_controller_i05e_cli.py build/tests/controller_i05e_cli_fixture build/bin/vctl-controller
python3 tests/test_controller_i06b_e2e.py /tmp/opencode/i06b/package/evidence/e2e
```

Preserved evidence prefixes `10-i05b-cli` through `14-e2e` contain exact commands and full
output. I-05B/C/D/E use **mock Servers**, not production E2E; I-05E's boundary
instrumentation is confined to its separately named test binary. Stable regression
includes main's existing Server/Agent/backend deterministic and mock-client TCP
suites, including 16-pair mocks; it is not 16-production-pair acceptance.

The initial capture launch was accidentally bounded by
an outer 1000 ms shell timeout (exit 143); its output is retained under
`evidence/initial-run-harness-timeout/`. It is an interrupted harness run, not a
compiler/test PASS or a diagnosed source regression. The complete subsequent
capture exited 0 for every command; no source repair or test relaxation followed
the interruption.

## Same-source E2E method and evidence boundary

The new test launches the exact `build/bin/vctl-controller`, canonical
`build/bin/vctl-server` and `build/bin/vctl-vehicle-agent --backend simulated`
from this single integration worktree. It records their SHA256s. Python does not
open a VCTL peer socket, implement a peer, synthesize receipts/telemetry or proxy
traffic. `stdbuf` only makes Server output observable; `strace` observes the
unmodified production Controller's successful send/receive syscalls. Controller
stdout uses a PTY, Agent diagnostics use drained pipes as required by production
logging. There are no production instrumentation, fake backend or wire changes.

Each run uses `tempfile.TemporaryDirectory(prefix='i06b-private-')` with no fixed
parent. Python selects its standard temporary root (honoring applicable temporary
environment variables, or a system fallback such as `/tmp`). The fresh directory
is mode 0700; it holds a mode-0600 external one-pair five-column DIC-1 `pairs.tsv`
and two distinct random test-only
32-byte PSKs. Clients receive only their respective secret in `VCTL_PSK_HEX`.
Server uses localhost and an OS-selected port. Raw syscall/auth material stays
private and is removed with temporary credentials. Export contains only nonsecret
process output, actions, binary hashes and decoded observations with auth payloads
omitted. No secret appears on a process command line.

E01–E06 individually require real process/log evidence and actual Controller wire
observations: authentication/ONLINE; matching explicit UNSTOP/OK and no controls
before fresh input; `set 40 10` and backend-correlated telemetry; manual STOP with
SAFE/neutral; one reason-3 idle STOP/no replay; Vehicle-only process replacement
while publishing, surviving Controller auth/counter, neutral telemetry1/applied0,
rejected locked input and deliberate new UNSTOP/new set before control resumes.
The smoke is bounded/observational, not exhaustive M3/M4 acceptance.

### Original integrated run — E01–E06 individually PASS

`14-e2e.json`: exit **0**, empty stderr. `evidence/e2e/summary.json` identifies
the one source root and exact binary hashes. `wire-observations.json` reconstructs
only successful syscall bytes through actual frame boundaries; auth payloads are
omitted. `controller.txt`, `vehicle-1.txt`, `vehicle-2.txt`, `server.txt` and
`actions.json` retain nonsecret runtime evidence. Server and both Agent instances
exit 0; Controller exits 0 after explicit quit. No child remains running.

| Check | Classification | Observed evidence in this run |
|---|---|---|
| E01 | **PASS** | Real Controller/Agent authentication, both ONLINE, `PAIR_ACTIVE pair_01`, initial telemetry1/applied0/axes(0,0) |
| E02 | **PASS** | Explicit UNSTOP1, matching result1/OK; Agent armed=1 but mode=SAFE and neutral; zero CONTROL_STATE before fresh set |
| E03 | **PASS** | Fresh `set 40 10` emits controls2–9; actual backend state advances applied2 onward, Controller receives matching accepted axes/correlation in telemetry |
| E04 | **PASS** | Manual STOP10/reason1; Agent SAFE/EXPLICIT_STOP, armed=0, confirmed neutral; telemetry retains accepted9 with zero axes, no replay |
| E05 | **PASS** | New explicit UNSTOP11 + fresh set; one STOP44/reason3 at operator-idle, Agent SAFE/neutral with accepted43 retained; no later control until another fresh armed episode |
| E06 | **PASS** | Before replacement UNSTOP45/controls46–50; Vehicle1 alone terminates. Same Controller auth survives OFFLINE→ONLINE; Vehicle2 telemetry restarts1/applied0/neutral. Locked `set 90 90` rejected. Fresh UNSTOP51/OK alone stays neutral; new `set -20 15` yields controls52–55 and matching telemetry; final STOP56 neutral |

Repeated backend acceptance with increasing controls proves real receipt-gate
progress through the Agent (CONTROL_RECEIVED is not routed to Controller); this
trace does **not** directly record Agent receipt-send-before-backend call timing.
That distinction remains covered by existing deterministic Agent tests, not a
new process-level timing claim. No mock supplies any E01–E06 VCTL peer.

Same-source production SHA256s (not included as binary payloads in the ZIP):

```text
63112a7ce2a0637b6bb65ddf025b69e9107e431afa1c74d1c4f16f115c3d3e39  build/bin/vctl-controller
861ca54acbde7ec6fccda0664dd72fb6d8276a08c3c5287ee4feb5a7bf7351b0  build/bin/vctl-server
f09c1f93c3646fdeaa14c8c4fe1fcf1014d3f914994545b013fa6757a9b5684e  build/bin/vctl-vehicle-agent
```

## Unchanged CLI limitations and separate cadence follow-up

Actual syntax is unchanged: `--host`, `--port`, required `--id`, optional
`--operator-idle-ms` (default 2000), private environment `VCTL_PSK_HEX`.
Commands: `help`, `unstop`, `set <throttle> <steering>` in [-100,100], `stop`,
`quit` (`exit` is also accepted). ONLINE is readiness only; matching OK arms
neutral, then fresh committed set is required. The displayed “20Hz” text is not
timing evidence, and displayed “actual” axes are accepted logical setpoints,
not measured physical speed/steering.

Known inherited limitations are deliberately not repaired in this port:

- Controller accepts numeric IPv4 only; no DNS/IPv6 or automatic reconnect.
  Restart the process for a fresh authenticated session after terminal retirement.
- Controller ID validation excludes `.` even though the shared canonical format
  permits it. Numeric flag parsing uses `stol` without whole-token checks and idle
  conversion is not comprehensively range-hardened. Use valid ordinary arguments.
- General auth/direction/enum RX validation and full C01–C13/C10 coverage remain
  incomplete. No new connect/TX-stall framework or hard STOP delivery bound.
- Whole-process stdin buffering/display backpressure is not fully bounded;
  Controller console writes can block. Current localhost smoke drains output.
- Exit 0 on several runtime-retirement paths is the inherited CLI convention,
  **not** proof of delivery, Vehicle SAFE or hardware stopping.
- Private Controller HMAC remains as reviewed; no shared auth extraction, private
  VCTL codec or compatibility shim is introduced.

**Cadence is OPEN as a separate potential follow-up.** I-06A's reported traced
publication intervals were approximately 49.9–75.3 ms. The unchanged Controller
loop uses a fixed 25 ms poll cap, elapsed-ms publication checks and samples only
when TX is empty. This task does not repair that scheduler or assert exact 50 ms
compliance, hard realtime guarantees or bounded network age. Tracing/OS scheduling
can perturb observations; successful functional E2E is not cadence acceptance.
I-06B's 45 adjacent within-episode traced CONTROL send intervals ranged from
approximately **50.27 to 75.09 ms** (median 72.59 ms). The idle STOP syscall was
observed about 2019.40 ms after the input-pipe write, not an exact CLI commit time.
`evidence/e2e-analysis.json` records these observations; neither interval statistic
closes the cadence question or proves a timing tolerance acceptable.

## Remaining work / NOT VERIFIED

- Full M3 negative/fault/backend-recovery/Controller-replacement matrix and broad
  malformed Controller RX coverage, controlled syscall-error/partial-TX process
  coverage, cross-VM/network impairment and sustained operation.
- Full M4 acceptance with 16 **production** pairs/32 clients, fairness, resource
  and fd-leak measurements, slow peers/backpressure and lifecycle stress. Existing
  16-pair Python mock regression must not be relabeled production acceptance.
- Exact realtime timing, production deployment/security/TLS, simulation physics,
  world/map/visualizer, sensors and physical actuation.
- ESP32/Pi hardware/serial bytes and bench timeouts/watchdogs; delayed physical
  ACK/SAFE/unknown-state design remains deferred in the unchanged contracts.
- VCTL's documented delayed-UNSTOP-after-recovery risk, missing sender-age/rearm
  token proof and already kernel-accepted stale bytes are not eliminated.

No full milestone completion, physical safety certification or production-ready
security claim follows from this integration. Stop at ZIP export for review;
adoption/commit/merge require a separately authorized decision.

## I-06B R1 — E2E temporary-directory portability correction

Review identified that the original E2E script hardcoded `dir='/tmp/opencode'`.
That directory is specific to the original execution environment and may not
exist on another Linux machine/CI runner, causing failure before E2E startup.
R1 removes only that `dir` argument and uses standard-library temporary-directory
selection. No assertion, credential handling, mode-0700/mode-0600 permissions,
localhost binding, real production peer, cleanup or auth/syscall-material removal
is changed. No existing directory is deleted/renamed to simulate absence.

R1 changes only `tests/test_controller_i06b_e2e.py` and this current handoff in
the repository, plus package report/evidence outside it. Makefile, all 17 exact
I-05E imports, production modules and frozen contracts remain byte-identical to
the reviewed I-06B export. Base/branch/worktree remain unchanged, with the entire
20-path integration patch uncommitted. The regenerated patch is cumulative from
the exact original main base, not merely the R1 delta.

The original archive is preserved as
`/home/minh/IT4062/host-file/IT4062-I-06B.pre-R1.zip` (SHA256
`0874a501cbabd6c8bc1d6231b29979290accea66090cbc6ed3a232ba74454415`).
Its full evidence and report/handoff history are retained in the new package.
Historical PASS results above are not substituted for the following R1 runs.

### R1 actual verification — portability corrected, overall HOLD

`evidence/run_r1_checks.py` captures full commands, source HEAD/branch/file hashes,
UTC start/end, elapsed time and stdout/stderr. All Make invocations pass the exact
argv element `CXXFLAGS=-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g`.
They run with `TMPDIR`, `TEMP`, `TMP` unset and Python bytecode generation disabled.

| Command (strict CXXFLAGS above) | Exit | Evidence / result |
|---|---:|---|
| `make check-toolchain` | 0 | `r01-toolchain` |
| `make -B all` | 0 | `r02-forced-strict-all`: actual forced strict compilation, empty stderr |
| `make controller` | 0 | `r03-controller`: target rechecked after forced compilation |
| `make server` | 0 | `r04-server`: target rechecked |
| `make vehicle` | 0 | `r05-vehicle`: target rechecked |
| `make all` | 0 | `r06-all`: target rechecked |
| `make test-controller` | 0 | `r07-test-controller`: 34/34 scoped unit/negative functions |
| `make test` | 0 | `r08-test`: complete stable regression; normal successful Python unittest stderr |
| `make api-check` | 0 | `r09-api-check`: syntax/type check only |
| `make -B build/tests/controller_i05e_cli_fixture` | 0 | `r10-i05e-fixture-build`: strict test-only fixture |

Focused I-05B/C/D/E commands shown in the original section were rerun unchanged
with temporary environment overrides unset: `r11-i05b-cli` through `r14-i05e-cli`,
each exit **0**. These remain real CLI/mock-Server tests, not production E2E.

Each E2E run used fresh independent keys, processes and external output directory:

```sh
env -u TMPDIR -u TEMP -u TMP PYTHONDONTWRITEBYTECODE=1 python3 tests/test_controller_i06b_e2e.py /home/minh/IT4062/host-file/I-06B-R1-evidence/e2e-1
env -u TMPDIR -u TEMP -u TMP PYTHONDONTWRITEBYTECODE=1 python3 tests/test_controller_i06b_e2e.py /home/minh/IT4062/host-file/I-06B-R1-evidence/e2e-2
env -u TEMP -u TMP TMPDIR=/home/minh/IT4062/host-file/I-06B-R1-evidence/custom-temp-root PYTHONDONTWRITEBYTECODE=1 python3 tests/test_controller_i06b_e2e.py /home/minh/IT4062/host-file/I-06B-R1-evidence/e2e-3
```

| Run / evidence | Exit | E01 | E02 | E03 | E04 | E05 | E06 |
|---|---:|---|---|---|---|---|---|
| `r15-e2e-1`, `evidence/e2e-1/` | **1** | INCONCLUSIVE | INCONCLUSIVE | INCONCLUSIVE | INCONCLUSIVE | INCONCLUSIVE | **FAIL** |
| `r16-e2e-2`, `evidence/e2e-2/` | 0 | PASS | PASS | PASS | PASS | PASS | PASS |
| `r17-e2e-3`, `evidence/e2e-3/` | 0 | PASS | PASS | PASS | PASS | PASS | PASS |

**Failure retained, not waived:** run1 completed all process interactions but
failed at the existing final `assert not any(f['type'] == 10 for f in rx),
'Server ERROR'`. The existing harness therefore leaves E01–E05 INCONCLUSIVE and
marks the active E06 FAIL; these classifications are preserved verbatim.
Decoded Controller observations show CONTROL50/axes(-25,15) sent at epoch
1794418423.570821, OFFLINE received at 1794418423.571328, and
`ERROR(code=3 PEER_OFFLINE, related_type=5 CONTROL_STATE)` received at
1794418423.611786, before the replacement ONLINE. This is consistent with an
in-flight control racing Vehicle retirement before Controller learns OFFLINE;
the exact cross-process cause/test-policy disposition is **not adjudicated** here.
No safety acceptance, no-ERROR assertion or timeout was changed, retried away,
whitelisted or weakened. Independent runs2/3 are separate observations, not a
replacement success for run1. Overall R1 remains **HOLD pending owner/reviewer
disposition**; no unrelated repair is authorized/performed.

**Portability evidence:** both TMPDIR-unset runs selected `/tmp/i06b-private-*`,
not `/tmp/opencode`. Run2 completed E01–E06 successfully with no dependency on an
OpenCode directory. Run3 honored the fresh caller-selected custom temporary root.
AST/source checks confirm the sole TemporaryDirectory keyword is `prefix` and
the script contains no `/tmp/opencode` path. Each `portability.json` records the
actual private path, removal of private material, all four production process
exit codes (0), and absence of live launch PIDs. No existing directory was
deleted/renamed. The test-only credentials and raw syscall files were removed;
only sanitized observations/process logs are exported, including the failed run.

All three runs used exactly the original production binary SHA256s recorded
above; the strict rebuild did not change them. Exact R1 scope checking proves
the script differs from the reviewed I-06B copy only by removing the hardcoded
`dir` argument, and all other 119 Git-visible files except this handoff are
unchanged. Cadence remains OPEN; R1 adds no realtime/load/hardware claim.

## I-06B R2 — Retirement-scoped ERROR verification

R2 keeps the existing branch/worktree and exact main HEAD
`21be6d089d84a2155ccc1aaf6b03292790ec71fe`, with the cumulative integration
uncommitted. Preflight compared all 121 Git-visible files with the R1 archive.
Only the same two authorized files (this handoff and the E2E script) change;
Makefile, the 17 exact imports, production modules and contracts remain unchanged.
The complete previous ZIP is preserved as
`/home/minh/IT4062/host-file/IT4062-I-06B.pre-R2.zip`, SHA256
`6cb3321ed3b116613a91b0f87064410174e5b641f44151ffedcaf5deca854f71`.
Its evidence is under `evidence/prior-r1/`, with report/patch/handoff copies in
`evidence/prior-r1-package/`. Paths in earlier sections describe those historical
archives; root `evidence/` now records R2. R1's FAIL/PASS/PASS is never relabeled.

### Contract and correction

Review established that the recorded CONTROL50 TX → OFFLINE RX → ERROR(3,5)
chronology is a legitimate lifecycle race, not itself a production failure.
VCTL v0.4 §12.1 requires rejection with `ERROR(PEER_OFFLINE, CONTROL_STATE)` when
control arrives while Vehicle is unavailable, retaining a healthy Controller
connection without queuing/replaying that control. §§12.4–12.5 require stopped
publication and fresh deliberate rearm/input across Vehicle replacement.
Controller spec §§3–4, §8 and Server spec §§5,9 agree. Contracts are unchanged.

`validate_retirement(frames, actions)` replaces only the blanket no-ERROR gate
with a scenario-specific evidence check, and strengthens E06:

1. Require a recorded Vehicle1 retirement request, clean actual exit and later
   Vehicle2 launch; a unique DISCONNECTED/OFFLINE in that retirement interval,
   followed by replacement ONLINE. Require confirmed active publication in the
   current human-set episode and a latest pre-OFFLINE command of CONTROL_STATE.
2. Any Server ERROR anywhere in the capture must be exactly `[3,5]` and strictly
   between that OFFLINE and next ONLINE **in decoded stream order**, including
   when multiple frames share a receive syscall timestamp. All other errors fail.
3. Require possible in-flight control evidence: a current-episode control sent
   before OFFLINE with sequence greater than the latest telemetry-confirmed
   applied sequence. Bound accepted ERROR count by that possible set's size.
   This is consistency/bounding only: telemetry is not a receipt ledger, and
   ERROR has **no command_seq**. No error is assigned to an exact command sequence.
4. From observed OFFLINE through new post-OK human `set`, reject every control.
   Exactly one new UNSTOP must follow new human `unstop` after ONLINE, use a
   continued larger sequence and receive its matching OK before fresh set.
5. Replacement telemetry starts1/applied0/neutral; all pre-input telemetry stays
   neutral with applied0, and reported mode remains SAFE. After fresh set, every
   control has fresh axes/newer sequence and telemetry must correlate to a
   genuinely transmitted fresh control, not a pre-retirement sequence.

The live E06 now also enters a rejected `set 90 90` immediately after observing
OFFLINE, in addition to the existing rejected locked set after ONLINE. Existing
authentication, STOP/idle, sequence, arming, neutral, telemetry, cleanup and
portability assertions remain. No production hooks/code, timing tolerance or
wire semantics change. No automatic UNSTOP or global ERROR whitelist is added.
Local STOPPED/neutral is checked behaviorally through rejected input and absent
publication; this is not direct inspection of private state or an exact immediate
timing guarantee. A trace lacking sufficient retirement evidence fails closed.

### Deterministic verifier validation

```sh
env -u TMPDIR -u TEMP -u TMP PYTHONDONTWRITEBYTECODE=1 \
  python3 tests/test_controller_i06b_e2e.py --test-verifier
```

`01-verifier.json`: exit **0**, empty stderr; all **13 deterministic cases**
complete (`01-verifier.stdout.txt`). This mode uses synthetic evidence only,
without sockets, processes, credentials, sleeps or replacement VCTL peers.

| Case | Required verifier result / observed test result |
|---|---|
| A: no Server ERROR | Accept / PASS |
| B: one evidenced retirement ERROR(3,5) | Accept / PASS |
| C: wrong ERROR code | Reject / PASS |
| D: wrong related type | Reject / PASS |
| E: same ERROR before / after transition (two cases) | Reject each / PASS |
| F: control after OFFLINE before deliberate rearmed input | Reject / PASS |
| G: no possible unconfirmed pre-OFFLINE control | Reject / PASS |
| H: excess ERROR count | Reject / PASS |
| I: automatic/extra UNSTOP | Reject / PASS |
| J: stale neutral-wait telemetry axes | Reject / PASS |
| K: old reconnect acceptance correlation | Reject / PASS |
| L: missing retirement evidence | Reject / PASS |

These are regression tests for the real verifier called by the full E2E path,
not permission to synthesize production results.

### R2 actual strict build/regression and five production E2Es

`evidence/run_r2_checks.py` records exact argv/cwd, base/branch, test-file SHA256,
UTC start/end, elapsed time, exit code and complete stdout/stderr. All commands
use temporary-root variables unset and `PYTHONDONTWRITEBYTECODE=1`. Each Make
row passes `CXXFLAGS=-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g` as one
argv element. No production source was repaired or test tolerance enlarged.

| Command (strict CXXFLAGS above) | Exit | Evidence / actual result |
|---|---:|---|
| `make check-toolchain` | 0 | `02-toolchain`: g++ 13.3.0 |
| `make -B all` | 0 | `03-forced-strict-all`: forced actual compilation of all outputs, empty stderr |
| `make controller` | 0 | `04-controller`: target recheck after forced build |
| `make server` | 0 | `05-server`: target recheck |
| `make vehicle` | 0 | `06-vehicle`: target recheck |
| `make all` | 0 | `07-all`: target recheck |
| `make test-controller` | 0 | `08-test-controller`: 34/34 scoped unit/negative functions |
| `make test` | 0 | `09-test`: complete stable regression, normal successful unittest progress on stderr |
| `make api-check` | 0 | `10-api-check`: syntax/type declarations only |
| `make -B build/tests/controller_i05e_cli_fixture` | 0 | `11-fixture`: strict separately named test-only fixture |

The unchanged focused I-05B/C/D/E CLI commands listed earlier also ran again,
each exit **0**, with evidence `12-i05b-cli` through `15-i05e-cli`. They still use
mock Servers, not three-production-peer E2E. Existing 16-pair mock regression
remains distinct from full production load acceptance.

Five fixed planned runs, not retries-until-green, invoked:

```sh
# N was separately 1, 2, 3, 4, 5; each path was fresh and unique.
env -u TMPDIR -u TEMP -u TMP PYTHONDONTWRITEBYTECODE=1 \
  python3 tests/test_controller_i06b_e2e.py \
  /home/minh/IT4062/host-file/I-06B-R2-evidence/e2e-N
```

Exact expanded commands are in `16-e2e-1.json` through `20-e2e-5.json`.
Every run created independent random credentials, launched new real production
Controller/Server/Agent processes, replaced only its Vehicle, removed temporary
private auth/syscall material and left no launch PID running. All four production
instance exit codes per run were 0. No new unexpected ERROR or failed R2 command
was observed; the original/R1 failures remain preserved as history, not hidden.

| Run | Exit | E01 | E02 | E03 | E04 | E05 | E06 | Accepted retirement ERRORs |
|---|---:|---|---|---|---|---|---|---:|
| 1 | 0 | PASS | PASS | PASS | PASS | PASS | PASS | 0 |
| 2 | 0 | PASS | PASS | PASS | PASS | PASS | PASS | 0 |
| 3 | 0 | PASS | PASS | PASS | PASS | PASS | PASS | 1 |
| 4 | 0 | PASS | PASS | PASS | PASS | PASS | PASS | 1 |
| 5 | 0 | PASS | PASS | PASS | PASS | PASS | PASS | 0 |

Runs3/4 each had one possible unconfirmed pre-OFFLINE control and one exactly
matching `[3,5]` error strictly within their retired-peer OFFLINE→ONLINE stream
interval. Those are lifecycle consistency observations, not invented exact
error-to-command associations. The other runs had no ERRORs. Each summary records
the gate's counts and OFFLINE/ONLINE timestamps; full sanitized observations,
actions and logs are retained under `evidence/e2e-{1..5}/`. `e2e-analysis.json`
aggregates actual outcomes. Strictly rebuilt production SHA256s equal the original
same-source values recorded above; no binary is packaged.

### R2 cumulative handoff and limits

The complete main-relative patch still has exactly **20 paths**, **19 additions**
and the pre-existing Makefile modification. All untracked additions are included
using an isolated export index, never a commit or real staging operation. Export
checks whitespace, clean exact-main patch application and all 121 applied-file
contents/modes, all 17 exact imports, the two-file R2 scope, preserved original
worktrees/refs, ZIP CRC, every member SHA256 and scoped secret-content checks.
Report and verification evidence distinguish archive integrity from runtime PASS.

Remaining limits are unchanged: incomplete full C01–C13/C10 and M3 fault matrix,
no 16-production-pair/M4 acceptance, no exact50ms/hard realtime claim, physical
actuation/serial/watchdog/security certification untested, and known VCTL/backend
residual risks. Syscall observations do not expose Controller private latch
timing, Server routing-time command identity for ERROR, or exact network age.
The verifier deliberately rejects ambiguous/missing retirement evidence instead
of generalizing its allowance to arbitrary ERRORs. Stop at ZIP export for review;
no commit, push, PR, merge or automatic adoption.
