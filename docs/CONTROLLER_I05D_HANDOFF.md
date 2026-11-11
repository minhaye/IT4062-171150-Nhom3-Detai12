# I-05D — Controller OFFLINE TX retirement

Technical handoff for ChatGPT review. Scoped Controller lifecycle/TX repair;
**not full C01–C13/C10 coverage, not E2E readiness or physical safety evidence.**
No commit, push, PR, merge, reset, rebase or stash was performed.

## Base, branch and contract compatibility

- Exact committed I-05C base / unchanged I-05D HEAD:
  `6ee051307d8118882930d9cd93f11a59b7369663`
  (`fix(controller): close session on UNSTOP timeout (I-05C)`). I-05C was clean
  before creating this worktree; I-05A/I-05B/I-05C source/tests/handoffs were read.
- Branch: `feature/controller-i05d-offline-tx`.
- Worktree: `/home/minh/IT4062/i05d-controller-worktree`.
- Latest available and live-verified `origin/main`:
  `21be6d089d84a2155ccc1aaf6b03292790ec71fe`. The protocol, Controller spec,
  integration contract, shared API contract and `include/vctl/transport.hpp`
  were read from that revision. Comparison against HEAD exited 0 with no diff.
- VCTL v0.4 / wire version 3, shared DTOs/encoder/parser/TxCursor, command and
  STOP reason fields, CLI/config, authentication and timeout meanings unchanged.
  Current Controller spec §§3–7 and C02/C03/C06/C10/C11 govern this repair.
- Existing worktrees (project, I-05A, I-05B, I-05C) and existing branch/ref tips
  remain unchanged. Preflight and final verification are exported as evidence.
  Live remote queries were read-only; no fetch/ref update was needed.

## Changed paths

1. `src/controller/tx_scheduler.hpp`: add private `on_peer_offline()` retirement;
   reject UNSTOP enqueue while unauthenticated/OFFLINE. No public API change.
2. `src/controller/main.cpp`: dispatch OFFLINE through that retirement action,
   immediately close on terminal return, and service readable lifecycle frames
   before sending writable work in the same poll pass.
3. `tests/test_controller.cpp`: five new deterministic test functions, retain
   all 24 existing functions/assertions; 29 scoped functions total.
4. `tests/test_controller_i05d_cli.py`: separately invoked production CLI /
   localhost mock Server smoke, reusing I-05B framing/PTY helpers.
5. `docs/CONTROLLER_I05D_HANDOFF.md`: this non-authoritative handoff.

`state_machine.hpp` needs no change: its existing OFFLINE transition already
neutralizes desired control, stops publication and cancels the pending UNSTOP.
No Server, Agent, backend, Makefile, shared public header or contract is edited.

## OFFLINE / ONLINE and frame-order behavior

- Every OFFLINE dispatch first becomes **local STOPPED**, desired `(0,0)`, no
  pending UNSTOP or periodic publication. A later canceled OK is ignored, even
  after ONLINE or while a newer transaction waits. Canceled completion cannot
  start a newer request's deadline.
- A selected CONTROL_STATE or UNSTOP with **zero transmitted bytes** is removed;
  queued UNSTOPs are removed as well. There is no ordinary-control FIFO/pending
  snapshot slot. Offline setpoints and UNSTOPs are not cached for later use.
- If any byte of the current CONTROL_STATE/UNSTOP has been sent, retirement is
  **terminal**: fail TX, clear retained work, disconnect local state, close TCP,
  stop the loop. Do not finish potentially stale motion/arming work into a new
  peer lifecycle. The remaining received-batch callbacks cannot revive it.
- Dropping a partial cursor happens only with terminal stream teardown, never
  by installing another frame on the same live stream. Subsequent enqueue/send
  on that scheduler is rejected without invoking the sender. No partial-frame
  splicing or false completed-command claim is made.
- Previously accepted mandatory STOPs and other non-retired events keep FIFO
  order. A partial STOP keeps its exact remaining bytes. A pending STOP may
  finish while OFFLINE, or precede a fresh human UNSTOP after ONLINE; it is not
  cached offline motion or an offline-created STOP. OFFLINE itself emits no
  STOP. Manual STOP entered offline remains local-only, as before.
- If terminal retirement loses a pending STOP, its delivery/application is
  explicitly **unconfirmed**. Neither socket acceptance, socket failure nor
  local STOPPED proves Vehicle STOP/backend application. Vehicle-side lifecycle
  and freshness safety remain independent responsibilities.
- Retained TX stays bounded: **one current frame + at most 16 queued required
  events**, no added control backlog. Existing overflow fails closed; no STOP
  event is silently coalesced to make room.
- ONLINE is readiness only. It does not restore desired motion, publish control,
  enqueue UNSTOP or reset the shared command generator. A surviving Controller
  TCP/auth session continues its positive sequence, with legal cancellation gaps.
  A fresh explicit human UNSTOP, full local send, matching OK before its existing
  1000 ms deadline, then **newly committed validated set input** are required.
- A retired partial-frame session cannot survive via ONLINE. The CLI exits;
  there is no new reconnect infrastructure. A separately launched Controller
  requires fresh authentication and deliberate UNSTOP/input under existing rules.

## Deterministic coverage

All new unit times are synthetic steady-clock points; send progress, EAGAIN and
EINTR are controlled callbacks, not inferred from kernel scheduling.

| Requirement | Assertions exercised |
|---|---|
| A / D / E | Zero-byte control seq=2 under EAGAIN is removed; offline input/UNSTOP rejected; ONLINE produces no work. Fresh UNSTOP seq=3, timely OK, neutral armed state, then fresh input produces control seq=4 with new axes, never old seq=2 |
| B | All 15 partial CONTROL boundaries, with/without a queued STOP (30 cases): terminal teardown; captured bytes are only the original prefix; parser reports truncated EOF, never a spliced next command; further sends are not invoked |
| C | Zero-byte, all 11 partial and full-send UNSTOP boundaries: cancel transaction; late OK before/after old deadline cannot arm. Partial cases fail closed; zero/full cases survive with increasing fresh seq and matching current OK |
| Mandatory ordering | Zero-byte and all 12 partial STOP boundaries: preserve first and queued second STOP; remove queued UNSTOP seq=3; fresh seq=4 cannot overtake either STOP. Exercise both offline progress and ONLINE before progress |
| F | 10,000 blocked OFFLINE/ONLINE + explicit-UNSTOP cycles: no stale bytes, no queued growth, continuous sequence. Separately retain current partial STOP + 16 STOP events through 10,000 EAGAIN/OFFLINE iterations; drain all 17 in order, no motion replay |
| G | Existing I-05A reason=3/C13/RFC HMAC; I-05B all partial STOP ordering/bounds/errors/correlation; I-05C exact 1000 ms expiry and CLI socket closure remain passing |

Successful captured streams are checked against shared encoder bytes and decoded
one byte at a time with shared FrameParser/decode_payload. Terminal partial cases
explicitly assert incomplete EOF rather than pretending frame completion.

## Commands and actual results

Run in the I-05D worktree at the base SHA above **with uncommitted changes**.
Evidence JSON records exact argv, cwd, HEAD/branch, changed-file SHA256 digests,
exit code and elapsed time; separate complete stdout/stderr are retained.
Compiler: `g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0`.

| Command | Exit | Result / evidence prefix |
|---|---:|---|
| `make controller` | 0 | Real default compilation; `01-controller` |
| `make test-controller` | 0 | Real compilation and 29 functions; `02-test-controller` |
| `make -B CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" controller test-controller` | 0 | Both forced strict compilations, no diagnostics, 29 functions; `03-strict`, final `16-final-strict` |
| `make -n test` | 0 | Inventory only, not runtime evidence; `04-regression-inventory` |
| `make test` | 0 | Stable historical-base unit/mock TCP regression; `07-stable-regression`, final `18-final-stable` |
| `make api-check` | 0 | Shared declarations syntax only; `08-api-check`, final `22-final-api-check` |
| `python3 tests/test_controller_i05b_cli.py build/bin/vctl-controller` | 0 | STOP/UNSTOP order and overflow closure; `09-i05b-cli`, final `19-final-i05b-cli` |
| `python3 tests/test_controller_i05c_cli.py build/bin/vctl-controller` | 0 | Withheld/late OK timeout closes session; `10-i05c-cli`, final `20-final-i05c-cli` |
| `python3 tests/test_controller_i05d_cli.py build/bin/vctl-controller` | 0 | Three lifecycle scenarios; `11-i05d-cli`, plus five repeated complete runs in `17-i05d-cli-repeat` |
| `g++ -Iinclude -I. -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer tests/test_controller.cpp src/common/protocol.cpp src/common/frame_parser.cpp src/common/transport.cpp -o build/tests/test_controller_i05d_sanitized` | 0 | Focused sanitizer build; `12-sanitizer-build` |
| `build/tests/test_controller_i05d_sanitized` | 0 | All 29 functions, no sanitizer diagnostics; `13-sanitizer-run` |

The I-05D CLI smoke tests fully sent pending UNSTOP cancellation, publishing
interruption, and a zero-byte queued UNSTOP behind valid STOP. OFFLINE/ONLINE/
canceled OK are sent together; a paused child is resumed with RX/stdin ready for
the queued case. Each surviving session remains stopped, rejects old/waiting
setpoints, continues the sequence, and needs fresh OK plus fresh input. PSK/nonce
are ephemeral in-memory mock fixtures, never printed or archived. The repeated
smoke is observational process-wiring evidence, not a deterministic partial-send
test or a newly added shared CI gate.

**Negative control:** exported the untouched exact I-05C tree, strictly compiled
its CLI outside all original worktrees, then ran the new smoke against it. That
smoke exited **1 as expected** at the unexpected-TX-after-OFFLINE/ONLINE assertion
in the queued-UNSTOP case. `14-baseline-negative` / `baseline-negative.*` preserve
the actual failure. The checking wrapper exited 0 because it explicitly required
that failure; this is not presented as an I-05C PASS. No modified-build test failed.

## Remaining technical risks / NOT TESTED

- No real Vehicle, backend, hardware or external network service was used. No
  current-main Server/Agent integration or three-executable E2E was performed.
  This base's stable tests use historical Server entrypoints/mock clients and
  standalone VehicleSafety, not current main's full implementation inventory.
- Bytes already fully accepted by the kernel before OFFLINE cannot be retracted.
  RX-before-TX prioritizes lifecycle messages actually dispatched in that bounded
  pass; it is not an atomic network-age or hard realtime guarantee. Server pair
  readiness/generation rules and Vehicle safety are still required. CLI smoke
  drains already-sent pre-OFFLINE controls separately from new publication.
- Process-level controlled partial sends and forced-retirement socket closure
  are **NOT TESTED** by the CLI smoke; exact prefixes/terminal scheduler behavior
  are unit-tested, while the production closure action is inspected in source.
- No new Controller TX-stall deadline. Permanently blocked mandatory STOP work
  remains bounded but has no newly guaranteed delivery/latency bound. Whole
  process stdin/display memory and broad RX validation are not repaired here.
- Sequence exhaustion/wrap, broad auth/direction/enum validation, general reconnect
  infrastructure, optional stress and full C01–C13/C10 remain outside this task.
  Delayed UNSTOP across backend recovery remains the documented v0.4 residual risk.
- Makefile's existing missing private-header incremental dependencies remain;
  use the forced strict command after header edits. The new smoke is separate.

## Export

`/home/minh/IT4062/host-file/IT4062-I-05D.zip` contains `report.md`, complete
I-05C-base-relative `changes.patch` including both new files, `git-status.txt`,
this handoff, `evidence/`, and `SHA256SUMS.txt` for every other archive member.
Export validation covers diff whitespace, exact-base patch applicability/content,
preserved original worktrees/refs, member checksums and ZIP CRC. No build binary,
pair file, real credential or private runtime log is included. Stop at export
for ChatGPT review; no complete E2E readiness is claimed.
