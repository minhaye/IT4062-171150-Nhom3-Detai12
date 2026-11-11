# I-05E — Controller command-sequence exhaustion safety

Engineering handoff for ChatGPT review, not a wire/API contract. **I-05E R1:
the reproduced I-05C intermittent failure is category A (racy test precondition).
Ordering-only test correction and requested scoped regressions PASS; adoption
remains pending ChatGPT/owner review. NOT E2E READY.** No commit,
push, PR, merge, reset, rebase, stash or package installation was performed.

## Provenance and scope

- Exact verified committed I-05D base / unchanged I-05E HEAD:
  `9ebc9a6b64c9bf7989071ea66843dbecd615d9a0`
  (`fix(controller): retire stale TX on peer offline (I-05D)`). I-05D worktree
  was clean, including untracked files, and its live remote branch matched.
- Branch: `feature/controller-i05e-sequence-exhaustion`.
- Worktree: `/home/minh/IT4062/i05e-controller-worktree`, reused for R1 at that
  exact SHA; no worktree was created/recreated or discarded in R1.
- Original-task inspection: available `origin/main` and read-only live remote main both:
  `21be6d089d84a2155ccc1aaf6b03292790ec71fe`. Current-main protocol, Controller
  spec, integration/shared API contracts were read. Their comparison with the
  base, engineering rules and public headers exited 0 with no differences.
- Original project and I-05A/B/C/D worktrees were clean. Original and R1 preflight
  record their exact branches/HEADs/status and all refs; export verification
  checks preservation. R1 did not fetch or change any refs.
- Scope: Controller-private allocation/lifecycle/TX, Controller-only tests, this
  handoff. Shared contracts/DTOs/codec/public headers, Server, Vehicle, backends
  and Makefile are unchanged. VCTL v0.4, wire_version 3 is unchanged.

## Changed paths and policy

1. `src/controller/state_machine.hpp`: private fallible allocator shared by
   CONTROL_STATE, manual/idle STOP and UNSTOP. CONTROL_STATE factory now returns
   an optional DTO, just as the event factories already did. No sentinel command
   is created on allocation failure. Existing test setup now explicitly models
   TCP connection before successful authentication.
2. `src/controller/main.cpp`: recognize exhaustion after timer handling, periodic
   allocation and each committed stdin command; immediately fail TX, close the
   socket and stop processing. Diagnostic explicitly denies confirmed Vehicle
   STOP delivery/application. No automatic reconnect or replay was introduced.
3. `src/controller/tx_scheduler.hpp`: enqueue/send refuse all work after sequence
   exhaustion and terminally clear retained TX before invoking any sender. This
   is defense in depth; the CLI also immediately performs existing teardown.
4. `tests/test_controller.cpp`: preserve all 29 earlier test functions and their
   assertions; adapt successful snapshot creation with an additional optional-
   success assertion, add five boundary functions (34 functions total).
5. `tests/controller_sequence_fixture.hpp`: one friend fixture can advance only
   the private last-allocated value on a live authenticated state. No public
   setter or production CLI/environment override; assertions remain mandatory.
6. `tests/controller_i05e_cli_fixture.cpp`: separately built test binary includes
   the real CLI, substituting a derived state object solely to advance the counter
   to UINT32_MAX-1 immediately after real authentication. Scheduler and all runtime
   control/codec/socket/teardown paths remain production code. Not shipped as the
   production Controller and not an authoritative Server sequence-validation test.
7. `tests/test_controller_i05e_cli.py`: boundary-instrumented CLI / localhost mock
   Server scenarios, then a separate uninstrumented production CLI fresh session.
8. `docs/CONTROLLER_I05E_HANDOFF.md`: this note.
9. `tests/test_controller_i05c_cli.py` (**R1 only**): capture unexpected bytes,
   frame/sequence/payload diagnostics, monotonic event times and failing-child
   output; synchronize a post-send event-loop turn before the paused case.
   No original safety assertion or timing tolerance is relaxed.

R1 preserves the original three production-file diffs and
`tests/test_controller.cpp` byte-for-byte, and preserves the three I-05E fixture/
smoke files byte-for-byte. Only this handoff and the existing I-05C test changed
during R1. Public headers, wire/API contracts, Makefile, common code, Server and
Vehicle remain unchanged. The cumulative review patch contains **nine paths**.

The last legal value is **UINT32_MAX = 4294967295**, allocated once; the counter
does not advance beyond it. Allocation begins at 1 after fresh authentication,
is shared across all three commands, and never rolls back for cancellations.
Vehicle-only OFFLINE/ONLINE does not reset it. Successful-auth notification can
reset it only while locally Authenticating, following fresh TCP setup; duplicate
notifications in an authenticated or retired state cannot rewind the namespace.
This narrow reset guard is not general auth/RX validation.

Issuing UINT32_MAX itself does not fail or discard that legal frame. The **next
eligible command allocation** fails with no DTO, latches an exhaustion flag and
calls the existing disconnected transition: local STOPPED, desired `(0,0)`, peer
OFFLINE, pending UNSTOP canceled, no ordinary publication. Manual/idle STOP
already latches STOPPED/neutral before attempting allocation. Offline-only STOP
remains local-only and consumes no sequence. An ineligible command allocates none.

The CLI closes rather than flushing old pending events. Partial bytes already
accepted into TCP cannot be retracted, but no new frame is spliced onto a partial
prefix. Scheduler retirement is terminal; a replacement session needs new RX/TX
ownership, authentication, ONLINE, deliberate UNSTOP/timely matching OK, and new
human control input. The current CLI exits; separately restarting it supplies
that fresh session. Numeric reuse across genuinely different sessions is legal.
Closing TCP/local STOPPED is **not proof of Vehicle SAFE or physical STOP**.

## Deterministic tests and actual wire evidence

| Requirement | Coverage |
|---|---|
| A/B | Fresh STOP=1, UNSTOP=2, CONTROL=3, STOP=4, exact shared-codec stream/parser checks; duplicate auth cannot reset. Existing fresh-UNSTOP tests also assert 1 |
| C/D/G | Each of CONTROL, STOP and UNSTOP allocates UINT32_MAX-1 then UINT32_MAX through the real allocator/TX. Check actual serialized sequence bytes `ff ff ff fe` then `ff ff ff ff`; next allocation returns no DTO, disconnects, cannot emit zero/wrapped/reused work or create a pending UNSTOP |
| E/J | Manual STOP with last-max CONTROL or UNSTOP at every zero/partial/full boundary (30 cases). Immediate neutral STOPPED, pending intent canceled, captured bytes remain the exact old prefix; partial EOF explicitly reports truncation. Also retire a partial cursor plus 16 queued STOP events |
| F | Next periodic tick fails terminally; 10,000 synthetic later ticks produce no allocation/publication/retry/send callbacks. Idle STOP at exhaustion while publishing and waiting also fails closed |
| H | Vehicle-only OFFLINE/ONLINE with surviving auth preserves UINT32_MAX; next explicit UNSTOP cannot restart from 1 |
| I | Same state object cannot reset merely through a late auth notification; fresh TCP/auth setup plus new scheduler permits seq=1, still needs ONLINE, explicit UNSTOP/OK and fresh input. Old scheduler stays terminal |
| J regression | Original I-05A C09/C13/RFC HMAC, I-05B partial-TX ordering/bounds/errors, I-05C exact timeout/deadline/result rules and I-05D retirement/inert ONLINE all pass deterministic tests |

Exact boundary setup skips prior values without billions of operations; it does
not alter allocator arithmetic or disable assertions. Successful captures use
the shared encoder, byte-at-a-time FrameParser and decode_payload. Failed
allocation produces no command to serialize. Controlled send callbacks prescribe
partial progress/EAGAIN/EINTR; these are not hardware or process-level TCP timings.

The CLI mock verifies real HMAC using fresh in-memory credentials, sends real
VCTL frames, and observes EOF with no subsequent command bytes for manual STOP,
periodic control, explicit UNSTOP and idle STOP exhaustion. Extra buffered stdin
cannot rearm after retirement. One exhaustion diagnostic, neutral state/closure
wording and no automatic reconnect are asserted. Fresh **production** CLI uses
UNSTOP=1 then fresh-input CONTROL=2. All five scenarios passed, then five complete
repetitions passed in the original task; R1 reran all five plus another five
complete repetitions, all exits 0. Partial TCP sends are deterministic unit
evidence, not claimed from these process smokes. Mock Server is not real
Server/Vehicle integration.

## Commands, compiler flags and evidence

Run on 2026-11-11 in the existing I-05E worktree at the exact base above with
uncommitted changes. ZIP `evidence/r1/` contains exact argv/cwd, UTC start/end,
exit codes, changed-source hashes and separate complete stdout/stderr, including
intentional/diagnostic failures. `evidence/prior/` preserves original-task logs;
those historical failures are not relabeled PASS. Compiler/runtime versions were
recaptured: g++ 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04.1), GNU Make 4.3,
Python 3.12.3, Linux 6.8.0-139-generic x86_64, glibc 2.39.

| R1 command | Exit | Evidence/result (`evidence/r1/`) |
|---|---:|---|
| `make -B controller`, then `make controller` | 0 each | `r01`, `r02`: actual default C++17 `-O2 -g` rebuild, then target check |
| `make -B test-controller`, then `make test-controller` | 0 each | `r03`, `r04`: 34/34 functions each |
| `make -B CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" all` | 0 | `r05`: force actual strict compiles of available apps/tests |
| `make CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" controller test-controller` | 0 | `r06`: strict Controller target + 34/34 unit tests |
| `make test` | 0 | `r07`: stable historical-base units and mock TCP suites, including 34/34 Controller |
| `make api-check` | 0 | `r08`: shared declarations syntax only |
| `python3 tests/test_controller_i05b_cli.py build/bin/vctl-controller` | 0 | `r09`: ordered STOP/UNSTOP, overflow closes |
| `python3 tests/test_controller_i05c_cli.py build/bin/vctl-controller` | 0 | `r10`: both corrected smoke scenarios |
| `python3 tests/test_controller_i05d_cli.py build/bin/vctl-controller` | 0 | `r11`: three lifecycle scenarios |
| `python3 tests/test_controller_i05e_cli.py build/tests/controller_i05e_cli_fixture build/bin/vctl-controller` | 0 | `r13`: five boundary/fresh-production scenarios; `r16-i05e-repeat-{1..5}` also exit 0 each |
| `env ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 build/tests/test_controller_i05e_sanitized` | 0 | `r15`: 34/34, empty sanitizer stderr |

Exact additional compilation commands (`r12`, `r14`, both exit 0):

```sh
g++ -Iinclude -I. -std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g tests/controller_i05e_cli_fixture.cpp src/common/protocol.cpp src/common/frame_parser.cpp src/common/transport.cpp -o build/tests/controller_i05e_cli_fixture
g++ -Iinclude -I. -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer tests/test_controller.cpp src/common/protocol.cpp src/common/frame_parser.cpp src/common/transport.cpp -o build/tests/test_controller_i05e_sanitized
```

### I-05C R1 diagnosis: established ordering race, not an I-05E regression

**Original blocker.** The uninstrumented assertion at original line 69 required
`peer.recv(4096) == b""` after UNSTOP, but discarded unexpected bytes on failure.
The original task saw initial modified FAIL, immediate PASS, 15/15 modified PASS,
and 14 PASS / 1 same-assertion FAIL on exact I-05D. Those runs did not record local
completion timestamps; their exact bytes cannot be recovered retrospectively.

**R1 observations, comparable revisions.** Exported exact I-05D with `git archive`
to `/tmp/opencode/i05e-r1/base`, not a Git worktree. Compiled exported-base and
current-modified production CLIs with identical g++ C++17 strict `-O0 -g` flags,
the same common sources, and the same Python harness/ephemeral auth/localhost
fixture. `repeat.py` interleaves base then modified per iteration. No load generator
was used; some diagnostic batches ran concurrently (recorded UTC times), so failure
rates are observations, not a statistical claim about either revision.

| Harness / binaries | Base | Modified | Aggregate exit |
|---|---:|---:|---:|
| Original ordering + diagnostic capture / uninstrumented production, 20 runs each | 17 PASS / 3 FAIL | 20 PASS / 0 FAIL | 1 |
| Original late-case ordering / observation-only trace builds, 25 each | 4 PASS / 21 FAIL | 1 PASS / 24 FAIL | 1 |
| Original late-case ordering / trace builds with a 50ms real post-send scheduling window, 3 each | 0 PASS / 3 FAIL | 0 PASS / 3 FAIL | 1 (expected reproduction) |
| Corrected two-scenario test / identical uninstrumented production binaries, 25 each | 25 PASS / 0 FAIL | 25 PASS / 0 FAIL | 0 |
| Corrected two-scenario test / same 50ms-window trace builds, 3 each | 3 PASS / 0 FAIL | 3 PASS / 0 FAIL | 0 |

The unexpected data in the relevant R1 failures is the exact complete 13-byte
frame **`5643544c030700050000000203`**: VCTL v3, type 7 STOP, payload
`0000000203`, sequence 2, reason 3 OPERATOR_IDLE. Not CONTROL_STATE, retry UNSTOP,
partial frame or EOF. The failed child's stdout shows WAITING setpoints rejected,
matching OK accepted into local ARMED_WAIT_INPUT, then one idle STOP. Cleanup
closes the mock socket and may cause subsequent child EOF; that cleanup EOF is
not the original peer observation. No movement/Vehicle behavior is inferred.

**Root cause.** Remote full-frame reception is not a synchronization barrier for
application-local completion bookkeeping. `ControllerTx::send_one` invokes
`send_some`, advances the cursor, then samples `steady_clock::now()` and calls
`mark_unstop_fully_sent`. Parent SIGSTOP can suspend the Controller after kernel
acceptance but before that sample/callback (even before send returns to userspace).
After SIGCONT, the sample occurs and the newly recorded 1000ms deadline starts;
the queued OK can therefore be timely against that deadline. The test's claim
that its 1.15s pause necessarily elapsed *after* local completion was false.
Production logs saying UNSTOP was sent occur at queue insertion, not completion,
so that earlier UI line cannot be used as the barrier either.

`trace_fixture-v1.cpp` / `trace_fixture.cpp` are investigation-only wrappers stored
in evidence, not production edits. They observe the timestamp actually passed
to the real completion method, result dispatch and timeout/idle transitions;
they do not modify deadlines or state outcomes. v2 optionally widens the ordinary
preemption window with a real 50ms `usleep` after real send progress, not a fake
clock. File I/O itself changes scheduling; trace failure rates are not production
rates. `analysis.json` joins parent/child CLOCK_MONOTONIC timestamps and gives
times relative to local completion. Representative **non-forced trace** failures:

| Observation (ms relative to recorded local full completion) | Base `natural-trace-03-0` | Modified `natural-trace-01-1` |
|---|---:|---:|
| Remote full UNSTOP observed | -1150.550 | -1150.568 |
| Parent SIGSTOP requested | -1150.534 | -1150.551 |
| Matching OK queued | -0.326 | -0.226 |
| Parent SIGCONT requested | -0.249 | -0.159 |
| Local completion sample, WAITING | 0 | 0 |
| OK dispatched, ARMED_WAIT_INPUT | +0.133 | +0.123 |
| One idle STOP, STOPPED/neutral | +854.617 | +855.277 |

These are **not** cases accepting a result at/after the locally recorded 1000ms
deadline. C07 fake-clock tests still enforce 999ms versus 1000/1001ms, every partial
send boundary, post-send clock sampling and terminal retirement. Category **A is
established for the test precondition**; no category B timeout-dispatch defect or
category C I-05E regression is demonstrated. This does not prove every production
timeout path correct, nor guarantee elapsed time from kernel acceptance under
arbitrary OS suspension. A stronger scheduling-independent acceptance-time
guarantee would require separate owner/contract review, not a concealed change here.

**Small deterministic ordering correction.** Only in the paused scenario, after
the peer receives UNSTOP, write `help\n` and observe its fresh help-menu response
(bounded 0.5s). Stdin handling precedes TX within a loop; therefore this newly
requested response must be on a later loop turn, after `send_one` has returned and
recorded completion. Startup help cannot satisfy it: it precedes the already
consumed ONLINE output. Help does not allocate commands, change state, or refresh
operator activity. Then send SIGSTOP and confirm stopped status with WUNTRACED
before the unchanged 1.15s pause and late OK/ready stdin injection. This establishes
the intended expired-deadline precondition without production hooks or extra sleep
guesses. The help output is included in all subsequent safety/output assertions.

The strict byte-empty EOF/RST requirement, 0.85–2.5s remote smoke tolerance, one
timeout diagnostic, neutral desired state, no ARMED, no reconnect and exit/stderr
checks remain. Any returned byte still immediately fails; new diagnostics decode
only for evidence, never whitelist an idle STOP. No retries or accepted failures.
`negative.py` disables expiry **only in an isolated exported-source mutant**:
both corrected withheld and late scenarios exit 1 on the same unexpected STOP;
the negative-validation driver exits 0 because both failures are required. No
Git worktree contains that mutation.

Two early forced-stop diagnostic batches (`forced-original`, `forced-late`, v1)
had a flawed self-SIGSTOP setup: either the withheld case was never resumed, or
parent/self stops raced and stopped the child again. Their six failures per batch
were socket timeouts, **not** the target assertion; retain them as invalid
experiments, not causal or regression evidence. The corrected v2 experiment uses
no self-stop and produces the actual target bytes on both revisions. Sources,
commands, failed-child output and exit codes for all experiments are preserved.

## Remaining limitations / integration blockers

- No current-main Server + Vehicle Agent + backend integration or three-executable
  E2E, hardware, motors or physical safety evidence. This historical base's stable
  tests exercise older Server entrypoints/mock clients and standalone VehicleSafety.
- The I-05C ordering defect is diagnosed/corrected as above. This remains a bounded
  observational process smoke, not an exact kernel-acceptance-time guarantee or a
  hard realtime test. A heavily descheduled host can fail its bounded waits; no
  tolerances were enlarged. Broad auth/direction/enum RX validation and full
  C01–C13/C10 evidence remain separate integration blockers.
- No general reconnect framework or new TX-stall deadline. Permanently blocked
  mandatory work is bounded but no new STOP latency/delivery bound is established.
  Already kernel-accepted bytes cannot be retracted by local exhaustion.
- Makefile's existing missing private-header/incremental test dependencies remain;
  force rebuild after header edits. New CLI fixture/smoke is separately invoked,
  not silently added to shared targets/CI. No Makefile change was necessary.
- Process-level forced partial writes at exhaustion, full malformed RX matrix,
  optional backpressure stress and production deployment are **NOT TESTED** here.
  Delayed UNSTOP across backend recovery remains the known v0.4 residual risk.
  No functional-safety or bounded-network-age claim is made.

## Review export

`/home/minh/IT4062/host-file/IT4062-I-05E.zip`: report, complete exact-base-relative
patch **including all new files**, status, this handoff, full evidence, SHA256SUMS.
Validation records diff whitespace, actual nine-file scope, patch applicability
and exact content on a clean exported base, preserved previous worktrees/branch
tips, no packaged credentials/private logs, ZIP CRC and every member checksum.
I-05A/B/C/D changes are already in the base, not repeated in this patch. Stop at
export for ChatGPT review; no adoption, commit or complete E2E approval is implied.
