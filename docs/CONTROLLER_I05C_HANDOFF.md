# I-05C — UNSTOP result timeout closes the Controller session

Non-authoritative handoff for ChatGPT review. **Dev1 authorized isolated
Controller compatibility work. Dev2 remains primary Controller owner; no Dev2
approval/adoption is asserted or obtained. Controller remains NOT E2E READY.**
No commit, push, PR or merge was performed in I-05C. Existing contracts remain
authoritative; historical I-05A/I-05B handoffs describe their earlier snapshots.

## Provenance and isolation

- Exact verified, already committed I-05B base:
  `3e9f0a32cb36dc70312ca24575c107271a314d8f`
  (`fix(controller): preserve STOP during partial TX (I-05B)`). Its committed
  source, tests and handoff were inspected; its worktree was clean before work.
- I-05B parent / unchanged I-05A HEAD:
  `727ee17af9975a3a52ed60188add66fc53b5ee9e`.
- Live `origin/main`: `21be6d089d84a2155ccc1aaf6b03292790ec71fe`.
- Live Dev2 `feature/controller-cli`:
  `3c869b1c6ba96fdbcdfee8b9b2c37d6a06a03cb3`.
- Original Dev1 checkout `/home/minh/IT4062/project`, branch
  `feature/simulated-backend-minimal`, HEAD
  `fde3fc0815b59c67aa6c4342ccab7060326bcb01`, clean.
- New isolated worktree `/home/minh/IT4062/i05c-controller-worktree`, branch
  `feature/controller-i05c-unstop-timeout`, created at the exact I-05B SHA.
- No original checkout, I-05A/I-05B worktree or original branch was edited. No
  fetch/ref refresh, reset, stash, rebase, merge or previous-task commit occurred.

Preflight inspected branch/HEAD/status/worktrees and live remote heads. Current
main's protocol, Controller spec, integration/shared API contracts, engineering
rules and transport header are byte-identical to the base copies (`git diff
--exit-code origin/main HEAD -- ...` exited 0). No conflict was found for this
repair; no authoritative contract or shared header was changed.

## Changed paths and production behavior

1. `src/controller/state_machine.hpp`: one private expiry helper is shared by
   timer processing and result acceptance. At `now >= full_send_time + 1000ms`,
   disconnect local state: STOPPED, desired `(0,0)`, peer OFFLINE, no pending
   transaction/publication or same-session UNSTOP permission. Result handling
   now requires an explicit monotonic dispatch timestamp and returns `TimedOut`
   on expiry, even without a preceding timer tick. Arming also requires current
   authenticated/ONLINE/WAITING state and complete local TX with matching seq.
2. `src/controller/main.cpp`: service deadlines before publication, after poll,
   before each committed input, before TX and before each decoded-frame dispatch.
   Result acceptance samples current steady time again. Both timeout paths call
   the same closure action: `tx.fail()`, `sock.reset()`, stop event processing,
   exit the loop/process. The old same-session retry invitation is removed.
   Diagnostics describe **local** STOPPED/neutral and closed TCP, not confirmed
   Vehicle actuation/STOP application. Parser/stdin objects die with the process;
   callbacks remaining in a received batch cannot act after `running=false`.
3. `src/controller/tx_scheduler.hpp`: **minimal timestamp correction only**.
   Add a callable-clock overload of `send_one`; sample after the final successful
   send returns. Keep the fixed-time overload for deterministic tests. Production
   no longer passes the pre-stdin/pre-send loop timestamp. The existing
   `current_kind_ == Unstop` and `current_unstop_seq_` completion correlation is
   unchanged. Queue insertion, first byte, another frame/STOP, canceled old
   completion and duplicate completion cannot start/extend the current deadline.
   Existing `fail()` already terminally clears cursor + bounded event queue and
   neutralizes/disconnects state; no scheduling or retirement redesign was needed.
4. `tests/test_controller.cpp`: retain the 17 earlier test functions/assertions,
   supply explicit result times and strengthen the precedence test's terminal
   state assertions; add seven deterministic functions below. HMAC unchanged.
5. `tests/test_controller_i05c_cli.py` (new): separately invoked real production
   CLI / test-only localhost mock Server smoke. Reuses I-05B framing/PTY helpers;
   fresh ephemeral PSK/nonce stay in memory and are never logged or archived.
6. `docs/CONTROLLER_I05C_HANDOFF.md` (this non-authoritative note).

The socket is closed rather than flushing old events after timeout. Abandoning a
partial cursor is teardown, never TCP frame splicing on a continuing stream.
`ControllerTx` remains failed and rejects further enqueue/send attempts. No
reconnect framework was added. A later process/session starts with fresh RX/TX,
must authenticate, receive ONLINE, receive a new explicit human UNSTOP and its
timely matching OK, then receive **newly committed** valid control input. Old
session bytes are not transferred; wire v0.4 carries no cross-session result ID,
so session ownership relies on the closed socket and separate RX/TX lifetimes,
not on claiming that identical numeric sequences identify different sessions.

## Deterministic tests (24 functions total, assertions enabled)

| Test name | Actual coverage |
|---|---|
| `test_c07a_exact_timeout_retirement` | Full send at synthetic 100ms; no timeout through 1099ms; exactly 1100ms disconnects/neutralizes; terminal TX retirement, one-shot expiry |
| `test_c07b_delayed_partial_tx` | All 11 partial UNSTOP boundaries; queue delay/WouldBlock/EINTR/first byte do not start the timer; early OK ignored; full send at 2500ms expires at 3500ms, not 3499ms; duplicate completion cannot extend it |
| `test_c07c_result_dispatch_deadline` | Without timer precheck, matching OK at 999ms arms only neutral; at 1000/1001ms expiry wins, for matching and mismatched results; subsequent OK ignored |
| `test_c07d_tx_retirement_no_replay` | Previously nonneutral episode, STOP then new UNSTOP; timeout clears partial cursor + 16 ordering-only fixture events; set/UNSTOP/STOP/control replay rejected; sender not called |
| `test_c07e_explicit_new_session` | Retired transaction cannot arm/retry; new object requires auth + ONLINE + explicit UNSTOP + fresh input; old scheduler remains terminal; not an implemented reconnect test |
| `test_c06_stop_offline_cancellation` | STOP/OFFLINE cancellation, late matching OK before/after old deadline ignored; old result cannot arm newer pending seq |
| `test_c07_completion_clock_after_send` | Injected send advances fake clock by 200ms; deadline is 1200ms, not 1000ms |

Earlier I-05A C09 reason=3, C13 500ms idle cancellation/one newer STOP, default
1000ms-result-before-2000ms-idle precedence and RFC 4231 case 2 HMAC all pass.
All I-05B partial control/UNSTOP boundaries, required STOP ordering, zero-byte
cancellation, canceled-frame/new-request completion correlation, bounded queue,
EPIPE/ECONNRESET and other-partial-frame tests remain passing. This is not full
C01–C13 or full C10 coverage.

## Exact commands and actual evidence

Run in the isolated I-05C worktree. ZIP `evidence/` contains complete separate
stdout/stderr and JSON exact argv/cwd/exit/time records, plus `capture.py`.
Toolchain: g++ 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04.1), GNU Make 4.3, Python
3.12.3, Linux 6.8.0-139-generic x86_64, glibc 2.39. No packages installed.

| Exact command | Exit | Observed result |
|---|---:|---|
| `make controller` | 0 | Actual default compilation |
| `make test-controller` | 0 | Actual compilation; all 24 functions complete |
| `make -B CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" controller test-controller` | 0 | Both forced strict compilations warning-free; all 24 functions pass |
| `make -n test` | 0 | Inventory inspection only, not test evidence |
| `make test` | 0 | Available stable historical-branch unit/mock TCP regression, including all 24 Controller functions |
| `make api-check` | 0 | Public declarations compile; syntax only |
| `python3 tests/test_controller_i05b_cli.py build/bin/vctl-controller` | 0 | Existing ordered STOP/UNSTOP + overflow-close smoke explicitly rerun |
| `g++ -Iinclude -I. -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer tests/test_controller.cpp src/common/protocol.cpp src/common/frame_parser.cpp src/common/transport.cpp -o build/tests/test_controller_i05c_sanitized` | 0 | Focused ASan/UBSan build |
| `build/tests/test_controller_i05c_sanitized` | 0 | All 24 functions, no sanitizer diagnostics |
| `python3 tests/test_controller_i05c_cli.py build/bin/vctl-controller` (initial) | 1 | Withheld case closed correctly; late readable OK caused Linux ECONNRESET, contradicting the smoke's EOF-only assumption |
| Same I-05C CLI command (final, `13-i05c-cli-final.*`) | 0 | Both cases pass after recognizing EOF or RST closure with deliberately unread late OK; no production change for this fixture correction |

Final CLI observation: withheld result -> EOF **1.006s** after mock observation
of the complete UNSTOP; paused process resumed with late matching OK and ready
stdin -> RST **1.150s** after observation. The latter uses SIGSTOP/SIGCONT to
force expiry/readability ordering, not to assert exact process scheduling. Both
assert no subsequent bytes, no ARMED diagnostic, one timeout/neutral/closure
diagnostic, process exit 0 (existing convention, **not delivery success**), and
no automatic connection. Wall-clock tolerance is bounded 0.85–2.5s; exact 1000ms
claims come only from fake-clock tests. Mock authentication checks real HMAC
response bytes. No actual Vehicle, backend or motor commands are involved.

## Residual blockers / NOT TESTED

- **Controller NOT E2E READY.** No current-main Server/Agent integration or live
  three-executable E2E proof; no backend/hardware actuation or safety certification.
  This base has historical Server listeners/router and standalone VehicleSafety;
  broader regression is not current main's Agent/backend test inventory.
- General peer-OFFLINE current/unsent TX retirement, command-sequence wrap,
  broad direction/auth/enum RX validation and full C01–C13/C10 remain separate
  blockers. No unrelated repair or general reconnect framework is included.
- No new Controller TX-stall timer; partial UNSTOP never fully sent has no result
  deadline yet. Existing idle/fatal-error paths still apply. No bounded STOP
  delivery or hard realtime scheduler latency is claimed.
- The Makefile's existing missing private-header test/incremental dependencies
  remain; use the forced strict command after header edits. New smoke stays
  separately invocable, not silently added to shared CI targets.
- Optional observational backpressure stress, process-level controlled partial
  writes/fatal errors across all CLI paths, and full malformed-RX matrix are
  **NOT TESTED** here. Delayed UNSTOP across fault recovery remains a v0.4 risk.

## Export / review

ZIP: `/home/minh/IT4062/host-file/IT4062-I-05C.zip`, containing `report.md`,
`changes.patch`, `git-status.txt`, this handoff, `evidence/`, `SHA256SUMS.txt`.
Patch is **I-05C only**, relative to exact committed I-05B SHA above, including
both new files; it excludes already committed I-05A/I-05B diffs. Export validation
records whitespace check, exact-base patch check/application/content comparison,
original-worktree/ref checks, ZIP CRC and member SHA256 checks. No build binaries,
credentials or private logs are included. Review before any separately authorized
adoption. **Dev2 approval/adoption and three-executable E2E proof are absent.**
