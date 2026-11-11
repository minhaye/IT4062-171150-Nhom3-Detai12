# I-05A R1 Controller reference handoff — scoped PASS

This is a **non-authoritative engineering handoff**, not a protocol, API, or
Controller contract replacement. Dev1 authorized this isolated reference patch.
**Dev2 has NOT reviewed, approved, or adopted it.** No commit, push, merge, or PR
was performed. The **scoped I-05A acceptance gates PASS after R1**. R1 explicitly
authorized correcting the invalid RFC HMAC expected-byte fixture; production
HMAC and state-machine code were not changed further. The prior HOLD/failure
history is retained below and in the ZIP. This is **not full Controller readiness**.

## Architecture and responsibilities

The intended path is Controller CLI → TCP/VCTL → Server → TCP/VCTL → Vehicle
Agent → backend interface → simulated or physical backend. There is no direct
Controller-to-Vehicle TCP connection. A visualizer is an optional read-only
backend observer, not a safety authority.

- **Controller:** human-input validation, authentication, shared positive command
  sequence, desired state, 50 ms publication, idle STOP, explicit UNSTOP intent
  and result correlation, and peer/status/telemetry display.
- **Server:** authenticated identity/pair authorization, application readiness,
  routing, session/generation ownership, bounded queues and control receipt gate.
- **Agent / VehicleSafety:** SAFE_LOCKED/SAFE_ARMED/CONTROLLED, independent
  freshness/lifecycle safety, UNSTOP decisions and asynchronous backend handling.
  CONTROL_RECEIVED acknowledges network validation, not backend acceptance;
  telemetry last_applied_control_seq tracks backend-accepted control only.

This worktree contains the historical Controller branch's Server and standalone
safety core. They have not been combined with current main's Server/Agent or
the original Dev1 checkout's simulated backend. Architecture is not evidence of
integrated implementation or physical safety.

## Provenance and compatibility authority

| Item | Verified value |
|---|---|
| Controller remote branch | `origin/feature/controller-cli` |
| Controller base / unchanged reference HEAD | `3c869b1c6ba96fdbcdfee8b9b2c37d6a06a03cb3` |
| Current main remote SHA | `21be6d089d84a2155ccc1aaf6b03292790ec71fe` |
| Isolated reference branch | `feature/controller-i05a-reference` |
| Isolated worktree | `/home/minh/IT4062/i05a-controller-worktree` |
| Preserved original branch | `feature/simulated-backend-minimal` |
| Preserved original HEAD | `fde3fc0815b59c67aa6c4342ccab7060326bcb01` |

A normal `git fetch origin` completed with exit 0 during the original I-05A resume.
R1 reused the existing worktree and rechecked live remote references without
recreating it or updating branches. Live remote queries and fetched
refs agreed; neither main nor Controller had advanced from the historical audit.
Current main's protocol, shared API, Controller specification, integration
contract, engineering rules, and all `include/vctl/` headers were inspected.
Their diff against the Controller base was empty. No contract conflict was
found for these fixes, and none of those files was changed.

Compatibility remains **VCTL v0.4, wire_version 3**: 8-byte header, big-endian
fields, existing shared DTO/codec/parser/transport APIs. STOP remains a 5-byte
payload; Controller USER_REQUEST=1 and OPERATOR_IDLE=3 use a positive shared
sequence. SERVER_SHUTDOWN=2 is Server-only. Idle defaults to configurable
positive 2000 ms; the fixed UNSTOP result deadline is 1000 ms after full local
send. Shared API documents contain historical pre-implementation descriptions;
actual build targets/source determine what exists, not those historical notes.

## Exact reference changes

1. `src/controller/hmac_sha256.hpp`, `Sha256State::finalize`: remove only the
   unused `zeros[64]` declaration. The existing per-byte zero-padding loop,
   cryptographic constants and authentication behavior are unchanged.
2. `src/controller/state_machine.hpp`, `check_timeouts`: change idle STOP reason
   from 2 to 3. No production deadline, sequence, state-transition or API change.
3. `tests/test_controller.cpp`:
   - **C09:** synthetic clock, nonzero desired axes, 39 simulated 50 ms
     publications, no idle at 1999 ms, idle at exactly 2000 ms. Assert next
     positive STOP sequence 41, reason 3, neutral local STOPPED state and no repeat.
     Shared encode → FrameParser → decode validates the complete golden frame
     `56 43 54 4c 03 07 00 05 00 00 00 29 03` and preserved sequence/reason.
   - **C13:** configure 500 ms idle, fully send UNSTOP(seq=1) at t0. At 499 ms
     remain waiting; at 500 ms emit one STOP(seq=2, reason=3), with no UNSTOP
     timeout. Matching OK after cancellation is ignored while the original
     result deadline is still live. Fresh set is rejected. Repeated checks
     through the old 1000 ms deadline and later emit neither STOP nor a surviving
     pending-UNSTOP timeout, demonstrating cancellation through public behavior.
   - **Independent timeout precedence:** default idle 2000 ms, full UNSTOP send
     at t0; no expiry at 999 ms, UNSTOP timeout at exactly 1000 ms, no idle STOP
     at 2000/2100 ms and no late-OK rearm. This tests the state-machine event,
     **not** CLI socket closure or all of C07.
   - **R1 fixture correction:** replace only the erroneous RFC 4231 expected
     digest bytes and their source comment with the Section 4.3, Test Case 2
     digest shown below. Preserve the `Jefe` key, data, full 32-byte assertion
     loop, HMAC implementation and all earlier test logic. The existing HMAC
     test still runs after the timing tests. All nine test functions now finish,
     including the final all-tests-passed output (9/9, not all C01–C13 coverage).

Only those three source/test files and this handoff are changed. Minor terminal
blank-line removal in the state-machine/test diff has no behavioral effect.
The frozen C01–C13 contract is untouched.

## R1 commands and actual outcomes

Compiler: `g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0`. All commands below ran
in the isolated worktree, based on the Controller SHA above, with uncommitted
reference changes. Exact argv, exit code and full separate stdout/stderr are in
the ZIP's `evidence/r1/` files. Prior HOLD evidence is under `evidence/prior-hold/`.

| Command | Exit | Observed R1 result |
|---|---:|---|
| `make controller` | 0 | Already up-to-date; no new compiler invocation in this command |
| `make test-controller` | 0 | Compiled test; all nine functions pass, including RFC HMAC |
| `make -B CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" controller test-controller` | 0 | Forced both real compilations with every strict flag; empty stderr; all nine functions pass |
| `make -n test` | 0 | Inspected broader target inventory before execution; dry run only |
| `make api-check` | 0 | Shared API syntax check only |
| `make CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" all` | 0 | Built remaining available historical-branch targets with strict flags; empty stderr |
| `make test` | 0 | All existing stable unit and mock-TCP regression targets pass, including Controller |

`evidence/r1/03-controller.*` through `09-broader-regression.*` contain actual
stdout/stderr and exit-code JSON records. The forced strict command verifies real
compilation even though the initial Controller target was already up-to-date.
No unrelated baseline failure was observed in the R1 regression. `make test`
uses this historical branch's Server listeners/router with mock clients and a
standalone VehicleSafety core, **not** current Server/Agent integration or a live
three-executable E2E run. Generated binaries are ignored build outputs, not edits.

## Historical HOLD — preserved failures and diagnosis

The following table records the **pre-R1 HOLD**, not the current result:

| Command | Exit | Observed result |
|---|---:|---|
| `make controller` | 0 | Compiled without warnings after patch |
| `make test-controller` | 2 | C09, C13 and independent precedence assertions pass; existing HMAC assertion then aborts (child status 134) |
| `make -B CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" controller test-controller` | 2 | Both real compiler commands use strict flags and finish without diagnostics; same HMAC runtime failure |
| `make -B CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" controller build/tests/test_controller` | 0 | Explicit build-only confirmation; both binaries compile, empty stderr; does not run tests |

Baseline evidence is also retained: `make controller` exited 0 with the unused
variable warning; `make test-controller` exited 2 at the invalid original C13
assertion before reaching HMAC; the strict command exited 2 at the warning-as-error.

The newly reachable HMAC assertion compared public RFC 4231 case 2 inputs
(`Jefe`, `what do ya want for nothing?`) against an incorrect pre-R1 expected
digest. Independent diagnostics compile and run both baseline and patched HMAC;
both match Python stdlib HMAC and [RFC 4231 §4.3](https://www.rfc-editor.org/rfc/rfc4231.txt):

```text
baseline / patched / Python / RFC:
5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843
incorrect pre-R1 fixture (retained here as history, corrected in R1):
5bdcc146bf60754e6a042426089575e7fb1e687ce6a74e4904579e0000a6e87f
```

The first differing byte is index 15 (zero-based). Diagnostic commands exited 0;
the baseline diagnostic compilation reproduced the original unused-variable
warning, while the patched diagnostic used `-Werror` without diagnostics. These
checks **did not turn the failing pre-R1 suite into PASS** or prove all
cryptographic inputs. Public RFC inputs are not project credentials.

Source implementation stopped upon that failure because the original instruction
required preserving existing vectors. Owner review was requested rather than
silently expanding the patch. The I-05A R1 instruction then explicitly authorized
correcting the expected bytes/comment to the RFC value. **That correction is now
included**, and the rerun gates above pass without modifying production HMAC.
The prior HOLD archive is preserved as
`/home/minh/IT4062/host-file/IT4062-I-05A.pre-R1-HOLD.zip`; its report, complete patch,
handoff and original build/test failures are also retained in the new ZIP.

## Verification boundaries and remaining work

- **Verified unit behavior:** parser, C03/C05/C06/C08 and C09/C13/new precedence
  assertions pass, followed by the corrected RFC HMAC fixture, nine functions
  total. Changed timing uses synthetic monotonic time, without sleeps or
  wall-clock races. C09 reason=3 and wire round-trip, C13 cancellation/late-OK/
  no-repeat behavior and 1000 ms precedence are verified at state-machine level.
- **Verified build:** forced strict Controller/test compilation, no warnings;
  broader strict build and stable regression pass. R1 changes only the HMAC
  fixture/comments and this document; production code is byte-identical to HOLD.
- **Verified broader regression:** protocol/metadata/codec/parser/transport,
  listener isolation, auth/registry/control-gate/application-guard unit tests,
  Server mock-TCP auth/pair/routing/16-active-pair scenarios, standalone
  VehicleSafety and Controller tests. No tests were skipped or assertions weakened.
- **NOT TESTED:** optional backpressure stress, live CLI-to-current-Server/Agent
  integration, real backend/hardware, or live three-executable E2E. No full
  C01–C13 coverage claim is made; the historical HOLD did not run broader
  regression, whereas R1 did. These results are not a safety certification.
- **Open I-04 blockers, deliberately unchanged:** partial-TX STOP loss/event
  scheduling; missing UNSTOP timeout session closure; frame TX correlation;
  stale TX retirement/state; command-sequence overflow; incomplete validation
  and C01–C13 coverage. The precedence test is not evidence that socket closure
  was repaired. Auth/CLI refactoring and simulator/backend work remain outside
  this patch. Delayed UNSTOP across fault recovery remains the protocol's
  documented residual risk.

**I-05A R1 scoped correctness/build/test gates PASS. This is not E2E READY;
independent review/adoption and the other Controller readiness gates remain open.**

## Dev2 review / later adoption

Dev2 can inspect the isolated worktree and the ZIP's complete base-relative
`changes.patch`, including this new document. Compare against the exact base
above and current main contracts; inspect all failure evidence first. On an
independently authorized clean Controller checkout, start with
`git apply --check /path/to/changes.patch`. If the branch has advanced, review
and adapt each hunk rather than blindly applying it. Review the authorized fixture
correction and retained HOLD evidence; rerun strict builds/tests and remaining
safety/integration gates, and follow the normal reviewed adoption process.
Nothing here requests automatic application, a commit, or a merge.

The original Dev1 checkout remains clean at its original branch/HEAD, local main
is not updated, and the Dev2 remote branch remains at the recorded base.
**Dev2 approval/adoption has NOT been obtained.**
