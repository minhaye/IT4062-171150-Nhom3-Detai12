# Dev2 — DEV2-FINAL-01: Endpoint and simulation completion

**Status:** Proposed correction package for owner coordination and implementation. This document records technical requirements and acceptance criteria; it does not approve a shared-contract change or a merge.

**Owner:** Dev2 (Controller, Vehicle Agent, Safety, backends, GUI, map and demo). Dev1 owns Network Core and coordinates integration. Shared changes require both owners' agreement.

**Goal:** Complete the software with the smallest correct changes to the existing candidate. Hardware is optional and outside this package. The developer may use any editor, coding assistant or development workflow consistent with the team rules. No specific AI tool, model, agent configuration or private report format is required.

For background, see [Dev2 start guide](DEV2_TASKS.md), [team engineering rules](TEAM_ENGINEERING_RULES.md), [integration contract](DEVELOPMENT_INTEGRATION_CONTRACT.md) and [protocol specification](PROTOCOL_SPEC_v0.4.md). This package prioritizes corrections to the reviewed implementation rather than requiring the historical UI mechanism. Existing approved contracts remain authoritative.

## 1. Context and baseline

Repository: https://github.com/minhaye/IT4062_Topic12_Code

Historical REVIEW-02 revisions (refresh Git and PR metadata; do not assume they are current):
- main: `6afdb60ac224aeb4839adde710cb459de0d39072`
- PR #26 (`feature/dev2-physics-visualizer`): `727b52a66d908a5201110f8327fa079372d97a69`
- PR #24 is a conflicting legacy candidate; do not merge or cherry-pick it wholesale.

Inspect actual source, current branch, dirty files, worktrees, remote refs, PR status, current main and candidate diff. Fetch without destructive changes. Preserve existing work. Continue the current PR #26 line or its explicitly agreed successor, not a new replacement architecture. If newer work already fixes a finding, verify it instead of reimplementing it. If branch selection or synchronization requires a merge/rebase/conflict resolution, obtain owner approval first. No reset, clean, stash, force-push, branch deletion or main merge. Do not edit another developer's worktree.

Review of the recorded candidate found a successful strict build and stable regression, and three real localhost pairs started successfully. The production run nevertheless failed on spatial/Safety consistency. These observations apply to the recorded revision only; reproduce or recheck on the current candidate. Keep useful HTTP Controller API, canvas renderer, Physics2DModel, fleet launcher and existing protocol path.

## 2. Requirements and ownership

IT4062 Topic 12: low-latency real-time control, continuous vehicle feedback, safe signal loss and reconnection, stop on loss. General rubric: concurrent Linux TCP clients, correct framing/partial I/O and network byte order, malformed data/disconnect handling, resource cleanup, documented protocol, warning-free Makefile, operational evidence. Rubric: architecture/concurrency 2, protocol/byte stream 2, functionality 1.5, robustness/load 1.5, code organization 1, individual defense 2.

Dev2 owns Controller, Agent, Vehicle Safety, backends, simulation, browser UI/map and demo. Dev1 owns Server, Shared Protocol, TCP Transport and network evidence. Preserve frozen VCTL v0.4 (wire byte 3), framing, message meanings, auth, receipt, STOP/UNSTOP and existing backend interface. No new wire fields, bypass control channel, optional hardware or firmware. All ordinary commands must pass Controller -> Server -> Agent -> Safety -> backend. No commercial-grade framework or speculative abstraction; use straightforward C++17/Linux, simple bounded state and readable control flow. Reuse code rather than rewriting working components.

Read `docs/DEVELOPMENT_ROADMAP.md`, `docs/B05_IMPLEMENTATION_CONTRACTS.md`, `docs/DEVELOPMENT_INTEGRATION_CONTRACT.md`, `docs/CONTROLLER_SPEC.md`, `docs/DEMO_SPEC.md` and relevant protocol/Agent/backend specs on current main. B05 pipe/pose mechanisms are proposals, not a mandatory UI technology. Before dependent implementation, coordinate R01–R06 as applicable: ownership/base, keyboard/idle/status/desktop, transfer/lease/STOP, backend/config/world, observation schema/lifecycle, two-host topology and acceptance. Offer the smallest concrete browser-compatible decisions for both owners to approve. Do not silently override approved behavior or freeze a proposed number as a new requirement. For unresolved decisions, implement independent unambiguous fixes first, document the blocked portion, and request agreement. Example decisions to confirm: Space/WASD/arrow mapping (existing docs and PR differ), finite input lease and STOP budget (B05 proposes 150 ms and 1 s), per-pair arm, local panel on machine A, Server/Agents/read-only map on B. No need to introduce pipe or datagram IPC merely to match historical proposals.

## 3. Mandatory blockers (REVIEW-02 F01–F04)

### F01 — One authoritative spatial backend

Historical source: `src/vehicle/main.cpp:64–66,175–215`, `src/backends/simulation_bridge.hpp:75–95`, `src/backends/simulated_backend.cpp:79–115`.

Observed in actual production three-pair run: after SAFE, pose x=48.275 with v=1.0, later x=48.455 with v=0.84 despite neutral telemetry; disconnect also showed SAFE with nonzero speed. Collision halted the display model while logical backend still reported applied throttle 95. Physics existed only when the viewer was enabled.

- Reuse Physics2DModel inside a concrete Agent-owned spatial backend implementing the existing VehicleHardwareInterface. Keep logical SimulatedBackend and HW01 behavior available. One backend owns accepted target, authoritative pose, readiness and SAFE/fault behavior; no viewer-driven shadow actuator.
- Honor existing submit/service/Accepted correlation, epochs/fences and SAFE completion rules. Do not report acceptance before actual application. Clear stale work on STOP, signal loss, fault and reconnect. Confirmed SAFE implies actual pose is stationary (no coasting after the SAFE confirmation). Collision must feed the existing backend fault/Safety path and latch as specified; no contradictory accepted target or publication. Reuse simple static-world collisions; do not add intervehicle physics or navigation.
- Make observation optional, read-only, and independent of backend service. Viewer absent, stalled, restarted or closed must not affect motion, safety or telemetry. Expose a bounded snapshot with validity/status/age and consistent world/spawn; no new VCTL pose fields. Retain existing renderer where possible.

### F02 — Deliberate per-pair arm; no automatic UNSTOP

Historical source: `src/controller/web_dashboard_assets.hpp:397–422`, timer calling `enqueue(v, { action: 'unstop' })` on `stopped`.

- Remove every timer/retry/reconnect-originated UNSTOP. AUTO eligibility is explicit per pair, not permission to rearm after STOP. A deliberate user arm is required after stop, fault, loss or reconnect; only eligible correlated UNSTOP result permits motion. Revoke arm/intent on stop/loss/fault/failed arm.
- Preserve manual release-to-neutral. AUTO uses fresh bounded setpoints only after deliberate arm; unaffected authorized AUTO pairs may continue. No old target or held key replay. Distinguish local HTTP admission, network receipt and remote actuation.

### F03 — Input authority and freshness

Historical source: dashboard `releaseKeys`, `selectVehicle` and input heartbeat (`335–359,425–453`); `src/controller/main.cpp` callback.

- Maintain simple per-pair MANUAL/AUTO/IDLE authority and freshness at the receiving Controller, not just JS flags. Obsolete inputs and old arm results must be rejected; check freshness even if browser freezes/disappears. Use monotonic timing, finite lease, epoch/generation or equivalent explicit invalidation.
- On focus loss, hidden page, source expiry or transfer: revoke affected authority and discard cached keys/targets/arms. For transfer, stop/revoke both affected sources in the agreed local order before granting destination authority; local STOP completion/retirement is not remote STOP ACK. Abort safely on uncertainty. Do not arm automatically. Fresh focused all-up then new press after correlated arm as agreed; holding a key across selection or arm cannot start motion. Ordinary key release remains neutral, not unnecessary STOP. Respect existing protocol idle/watchdog deadlines (Agent control watchdog 250 ms; Controller default idle 2000 ms); do not extend these via browser heartbeat or replay.

### F04 — STOP priority and bounded work

Historical source: dashboard `enqueue/pump:212–236`, `stopSelected/stopAll:371–395`.

- Revoke at STOP capture, prioritize STOP over unsent browser work, clear pending arm and motion, bound/coalesce queues and HTTP requests, and invalidate late responses. No earlier unsent UNSTOP can survive STOP. Bound in-flight uncertainty: abort/retire affected local authority if ordering cannot be assured; receiver-side lease protects loss. STOP_ALL revokes all pairs; GUI exit must fail safe.
- Preserve existing wire TX rules: finish a partially sent TCP frame or retire the socket; never splice. Do not violate prior required ordering, receipt barrier or manufacture remote STOP ACK. No new wire messages.

## 4. Important corrections within the same scope

- F05: `src/controller/command.hpp` parse_int and `main.cpp` argument parsing. `set 4294967296 0` was incorrectly accepted as `(0,0)` on main and PR #26. Fully parse and range-check before narrowing; reject overflow, partial tokens, invalid axes/port/idle; cover boundaries.
- F06: `src/backends/web_visualizer.cpp` detached client workers capture `this`; two-second waiting does not prove worker lifetime. Use a bounded, interruptible observer loop or tracked sockets with joined workers. No viewer blocking in Agent/Safety path. Verify stalled clients and teardown; no lifetime race or leaked FD.
- F07/F09: `src/controller/main.cpp`, dashboard and Controller RX. Publish genuine validated VehicleStatus, accepted target, local intent and pose separately, with validity/source age; clear old telemetry on offline/generation change. Retire ordinary publication on relevant locked/fault status; check RX direction/phase/enum compatibility with existing contract. Do not label local publication as confirmed remote CTRL or HTTP success as applied.
- F08: `web_drive.hpp`, `web_drive_server.hpp`. Strict, bounded request schema; reject invalid/ambiguous JSON or partial numeric tokens, bound request/response/connection processing. Keep control endpoint local/token-protected. Avoid new dependencies unless justified and approved.
- F12/F13: `scripts/dev/vctl-fleet.sh`. Preserve standalone one-to-one operation. Own launched processes via reliable session identity; clean up on partial startup/failure/normal exit (including temporary credential copies), distinguish open port from authenticated readiness. Document bash invocation or use agreed executable mode. Support the agreed split A/B LAN runbook, not a same-host-only demo. Do not create remote browser actuator bypass or expose secrets.
- F15: local sandbox may remain clearly labeled physics-only; never use it as network acceptance evidence.

## 5. Allowed changes and coordination

Allowed: `src/controller/`, `src/vehicle/`, `src/backends/`, endpoint-specific tests and existing demo scripts; relevant endpoint documentation for approved behavior only. Do not modify `src/server/`, `src/common/`, `include/vctl/`, frozen protocol, Dev1 tests or private study files. Makefile/CI and shared docs are joint: propose exact minimal changes and coordinate before editing. If needed for a local build, use a disposable copy or separately approved build wiring. Coordinate changes to shared test files with Dev1. Report any actual Server/shared defect with a minimal reproducer instead of fixing it yourself. Use small readable changes; no unrelated cleanup.

## 6. Verification before requesting integration

Use exact candidate revision or clearly identified dirty candidate with full patch and changed source. Record strict clean build commands/exit codes/logs; inspect actual Makefile. Run `make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check`, `all`, `test` (adapt to targets and approved build wiring). Keep old CLI and logical backend compatible. Reuse existing regression fixtures and add focused tests for each F01–F09 and F12 as needed. Include negative controls, not just PASS labels.

Required local evidence:
1. Actual Controller + Server + Agent executables: 1:1 logical and spatial modes, three independent spatial pairs, accepted-target/telemetry/pose trace, deliberate arm and manual/AUTO/IDLE behavior, STOP_ALL, peer isolation.
2. STOP, loss, watchdog, reconnect, collision: show stationary authoritative pose at/after confirmed SAFE; no stale replay; unaffected pair remains healthy. Check motion and safety without viewer and through viewer restart. Pose observer alone is insufficient evidence.
3. Browser/API delayed or failed responses, pending UNSTOP then STOP, held-key transfer, focus/lease expiry, old input and late arm; bound queues and in-flight operations. Test actual browser keyboard/focus if available; label headless JS/API separately.
4. Malformed input, integer boundaries, status invalidation and observer slow-client shutdown; owned process and FD cleanup, rollback on failed launch.
5. Document actual A/B LAN deployment commands and agreed topology; run only if two authorized hosts are available. Final joint acceptance will cover actual desktop, physical LAN interruption/recovery and separate 16 real spatial pairs/32 sessions (not 16 mock pairs). Do not claim those results from localhost. Hardware is not required.

Use bounded timeouts, temporary test credentials, sanitized evidence, and only clean up processes created by the test. Report failures honestly. No mandatory new features beyond this brief.

## 7. Definition of done and pull request

- Confirm ownership, candidate baseline and applicable open behavior decisions with Dev1. Implement independent corrections without waiting on unrelated decisions.
- Address F01–F04 before integration. Address or explicitly disposition the remaining applicable findings with evidence; F10 and F14 are joint tasks, F11 belongs to Dev1, and F15 is optional.
- Update the existing PR #26 or its agreed successor with a concise technical summary, base/head SHA, changed modules, contract impact, finding-to-fix mapping, exact test commands and exit codes, and reproducible sanitized evidence. Include failures and NOT RUN limitations; do not treat CI alone as acceptance.
- Use the repository's existing PR and review rules. Do not merge your own candidate into main or merge PR #24 wholesale. Ask for review once the corrected candidate is available.
- Final desktop, LAN and full spatial load acceptance is joint work after integration. No hardware implementation is required.

Keep secrets, credentials, private logs and personal AI configuration out of the repository. Technical requirements and sanitized test evidence may be shared through the normal PR workflow.
