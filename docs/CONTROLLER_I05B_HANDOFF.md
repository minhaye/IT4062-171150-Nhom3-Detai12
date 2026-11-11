# I-05B — Preserve required STOP during partial Controller TX

Non-authoritative engineering handoff for ChatGPT review. **Dev1 authorized
isolated compatibility work; Dev2 remains primary Controller owner and has NOT
reviewed, approved or adopted this patch.** No commit, push, PR or merge was made.
This is a scoped STOP/TX repair, **not full C10 PASS and not E2E READY**.

## Provenance / isolation

- Exact committed I-05A base and unchanged branch HEAD:
  `727ee17af9975a3a52ed60188add66fc53b5ee9e` (`fix(controller): correct baseline
  safety tests (I-05A)`). It contains the reviewed R1 source/tests/handoff.
- Target branch: `feature/controller-i05b-stop-tx`.
- Worktree: `/home/minh/IT4062/i05b-controller-worktree`.
- Verified live `origin/main`: `21be6d089d84a2155ccc1aaf6b03292790ec71fe`.
- Verified live Dev2 `feature/controller-cli`:
  `3c869b1c6ba96fdbcdfee8b9b2c37d6a06a03cb3`.
- Original Dev1 checkout: `/home/minh/IT4062/project`, branch
  `feature/simulated-backend-minimal`, HEAD
  `fde3fc0815b59c67aa6c4342ccab7060326bcb01`, clean.
- Original I-05A checkout: `/home/minh/IT4062/i05a-controller-worktree`, branch
  `feature/controller-i05a-reference`, HEAD at the exact base above, clean.

Preflight inspected local branches/refs, all worktrees and live remote refs;
the target path/branch did not exist. I-05A was already committed and clean: no
automatic I-05A commit or edits were performed. The new branch was created at
that verified commit. Current main's protocol, Controller specification,
integration/shared API contracts, transport header and engineering rules are
byte-identical to these base copies (`git diff` empty), so those current-main
contracts were used, not historical README implementation claims. No fetch,
remote-ref update or changes to original branch tips were needed.

## Exact changed paths

1. **`src/controller/tx_scheduler.hpp` (new):** private `ControllerTx`, wrapping
   the existing shared `TxCursor`, shared encoder and one injected send attempt.
   Keeps current frame metadata plus at most 16 required serialized events.
   No ordinary-control FIFO or extra control snapshot slot is introduced.
2. **`src/controller/main.cpp`:** route manual STOP, idle STOP, UNSTOP and
   AUTH_RESPONSE through this scheduler; publish only when TX is empty; keep
   writable interest while required events remain. Overflow/encode failure
   closes immediately, fatal TX exits to teardown, and all terminal loop exits
   neutralize local state and close the socket. Stop processing additional
   stdin/RX messages after a queue failure. Diagnostics explicitly distinguish
   local STOPPED/socket closure from unconfirmed Vehicle STOP application.
3. **`src/controller/state_machine.hpp`:** add a sequence-qualified full-UNSTOP-
   send overload. It delegates to the unchanged timer method only for the current
   matching request. This small dependency is necessary because the queue can
   finish a canceled partial UNSTOP while a newer explicit request waits behind
   STOP. Neither that old completion nor a STOP/control completion may start the
   newer request's 1000 ms timer. Existing state-machine behavior and I-05A fixes
   otherwise remain unchanged.
4. **`tests/test_controller.cpp`:** retain all nine I-05A tests/assertions;
   add eight focused TX tests, production codec/parser checks and an assertion-
   enabled build guard. No disabled or weakened assertions.
5. **`tests/test_controller_i05b_cli.py` (new):** separately invoked production
   CLI/mock-Server TCP smoke for stdin/poll/scheduler ordering and overflow close.
   It generates an ephemeral mock PSK in memory, never records it, checks real
   authentication response bytes, and synchronizes on ONLINE through a PTY.
6. **`docs/CONTROLLER_I05B_HANDOFF.md` (this file).**

Shared headers, codec/framing/transport implementation, contracts, Makefile,
Server, Vehicle and backends are unchanged. Dev2's original branch is unchanged.

## TX invariants and bounded policy

- Manual/idle STOP uses the existing state machine to become local STOPPED,
  neutral desired `(0,0)` and cancel UNSTOP before attempting scheduling.
- From the first positive send byte, the current frame is immutable. Complete
  all its remaining original bytes before any following frame, or fail/close
  the session. WouldBlock and Interrupted preserve offsets and queued events.
- STOP discards a selected **zero-byte** control, and cancels zero-byte UNSTOP
  in the current slot or event queue. It never cancels a partial UNSTOP/frame.
  Cancellation does not rewind/reuse the shared positive sequence.
- STOP events are not coalesced. Existing required events retain FIFO order;
  a newer explicit UNSTOP cannot replace or overtake an earlier STOP, even when
  that STOP has sent zero bytes. A canceled partial UNSTOP's late OK cannot arm.
- Controls are sampled only while publishing and TX is empty, as in the original
  loop. While busy, retain no ordinary-control backlog. STOPPED rejects ordinary
  controls; after STOP there is no stale unsent motion to replay.
- **Maximum retained work: one current frame + 16 queued required events.** Each
  encoded frame uses the shared bounded VCTL sizes. There is no unbounded STOP
  FIFO. If another required event would exceed 16 queued entries, retire the
  session and close rather than silently dropping it. Zero-byte UNSTOP cancellation
  is the explicit supersession exception, not general mandatory-event coalescing.
- `send_one` performs at most one send call per invocation. Full UNSTOP completion
  reports its own sequence, never merely “some frame completed.”
- A fatal send error makes the scheduler terminal, neutralizes/cancels local
  state and retires TX. The CLI then closes its socket. No bytes/events are reused
  on that failed stream. Existing CLI error exit-status convention (0) is retained;
  it does **not** mean delivery success.
- Full local TCP acceptance proves neither Vehicle receipt nor SAFE/backend
  application. STOP does not acquire an ACK or physical-delivery guarantee.

## Tests and evidence

Compiler: `g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0`.
Commands run in the isolated worktree unless their JSON record says otherwise.
ZIP `evidence/` stores exact argv, working directory, exit code, elapsed time,
and separate complete stdout/stderr for each numbered command. Empty stderr
files are included. The capture script is included for reproducibility.

| Command | Exit | Actual evidence |
|---|---:|---|
| `g++ --version` | 0 | Compiler identification |
| `make controller` | 0 | Real default Controller compilation |
| `make test-controller` | 0 | Real default test compilation; 17/17 scoped functions |
| `make -n test` | 0 | Inspected stable regression inventory, dry run only |
| `make -B CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" controller test-controller` | 0 | Forced actual strict builds and all 17 functions; no diagnostics |
| `make test` | 0 | All available historical-branch stable unit/mock TCP regression targets |
| `make api-check` | 0 | Shared declarations compile; not runtime evidence |
| `g++ -Iinclude -I. -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer tests/test_controller.cpp src/common/protocol.cpp src/common/frame_parser.cpp src/common/transport.cpp -o build/tests/test_controller_i05b_sanitized` | 0 | Independent sanitizer build |
| `build/tests/test_controller_i05b_sanitized` | 0 | All 17 functions; no sanitizer diagnostics |
| `python3 tests/test_controller_i05b_cli.py build/bin/vctl-controller` | 0 | Actual CLI plus test-only TCP Server; STOP-before-new-UNSTOP and overflow EOF |

Final reruns after the last strengthened sequence assertion are separately
recorded in evidence. Package validation logs record diff checks, exact-base
patch application/content comparison, original-worktree/ref checks, SHA256 and
ZIP CRC validation; packaging is not a substitute for runtime tests.

### Deterministic coverage (A–E)

- **A:** all 15 nonempty partial boundaries of a 16-byte CONTROL_STATE, for
  manual and idle STOP (30 cases). Original remaining bytes precede STOP,
  WouldBlock/EINTR preserve it, STOP eventually emits after progress resumes.
- **B:** zero-byte control under WouldBlock, manual/idle STOP replaces it.
  Assert complete golden STOP bytes including seq=3 and reason 1/3; no stale
  control bytes are emitted.
- **C:** all 11 partial boundaries of a 12-byte UNSTOP, manual/idle STOP (22
  cases). Immediate local neutral STOPPED before further TX, unchanged frame
  boundary/order, late OK ignored before/after completion. Additional tests
  cover zero-byte current/queued UNSTOP cancellation, partial/zero-byte STOP
  followed by newer UNSTOP, and old-frame/new-request timer correlation.
- **D:** 10,000 blocked control submissions, no control FIFO growth; 16 distinct
  STOPs retained behind a partial control, each eventually emitted in sequence.
  Additional post-STOP control submissions are rejected, not replayed. A separate
  overflow case fills current+16 and fails closed on the next required event.
- **E:** injected EPIPE and ECONNRESET while a STOP waits behind a partial control.
  State becomes disconnected/STOPPED/neutral, queues retire, subsequent TX does
  not invoke the sender, and captured bytes contain only the original prefix,
  not a completed STOP. These are controlled send outcomes, not physical errors.
- **Other VCTL frame:** a partial AUTH_RESPONSE finishes before STOP, using an
  explicitly non-authenticating all-zero DTO as an ordering-only fixture.
- All successful captured streams are compared byte-for-byte with actual shared
  encoded frames and decoded one byte at a time through shared FrameParser and
  `decode_payload`, ending with clean EOF/frame boundaries. No timing/sleep is
  used to obtain partial writes; tests prescribe exact progress/error outcomes.

I-05A rechecks are unchanged and pass: **C09 reason 3**, **C13 cancellation**,
**1000 ms UNSTOP precedence** over default idle, and full **RFC 4231 case 2 HMAC**.
The new CLI TCP smoke does not claim controlled partial sends; it only checks
production wiring. Broader `make test` uses historical Server listeners/router
with mock clients and standalone VehicleSafety, not current main's Agent/backend.

## Remaining blockers / NOT TESTED

- Controller remains **NOT E2E READY**. No full C01–C13 or full C10 claim.
- Existing UNSTOP-result timeout still logs a same-session retry invitation
  rather than closing the session. Only timing precedence was rechecked here;
  session-timeout closure was not repaired.
- Peer-OFFLINE retirement of unsent/current TX, broader session/auth/RX validation,
  result acceptance/deadline validation and command-sequence overflow remain
  separate Controller blockers. This task only qualifies TX completion by sequence
  where necessary for STOP/newer-UNSTOP ordering; it is not a general lifecycle fix.
- No new Controller TX no-progress/stall timer was implemented. Permanently
  WouldBlock TX retains bounded pending STOP until progress or session termination;
  no bounded STOP latency or 1000 ms Controller stall-close claim is made.
- **NOT TESTED:** controlled syscall errors injected through the entire running
  CLI, process-level SIGPIPE/broken-peer behavior in every C10 path, optional
  observational backpressure stress, current-main Server/Agent integration,
  full three-executable E2E, backend actuation or hardware. Shared transport's
  existing SIGPIPE test runs in `make test`, not a full Controller C10 proof.
- Makefile is intentionally unchanged. It does not list the new private header
  as an incremental dependency (existing Controller tests likewise lack private
  header dependencies); use the forced strict command after header edits until
  the owner separately coordinates build-dependency adoption. The new Python
  smoke is separately invoked, not silently added to shared regression targets.
- Wire v0.4 delayed UNSTOP across fault recovery remains a documented residual
  risk. This patch is not a functional-safety certification.

## Review / adoption / delivery

ZIP: `/home/minh/IT4062/host-file/IT4062-I-05B.zip`. It contains `report.md`,
complete base-relative `changes.patch` including new files, `git-status.txt`,
this handoff, full `evidence/` and `SHA256SUMS.txt` (every other archive member).
The patch excludes all I-05A changes: those are already in the exact committed
base. No binaries, PSKs, pair files or private runtime logs are packaged.

Review against the exact base/current contracts, then have Dev2 independently
review/adopt on an authorized clean checkout. Do not blindly apply to an advanced
branch. Re-run strict builds, scoped tests and remaining Controller/integration
gates after any adaptation. **Dev2 approval/adoption has NOT been obtained.**
