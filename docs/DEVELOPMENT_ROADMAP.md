# Development roadmap

**DOC-01, 2026-12-09.** The architecture design phase is complete. This roadmap supersedes earlier product proposals; package scopes and numeric defaults are proposed until approved. No source implementation or ownership transfer is authorized here.

## Reviewed baseline

`5de39b45de5c911c2ebb2b9e14e7494a105005c1`, PR #23 on `main`.

- **Implemented foundations:** transport/framing and codec (M1), auth/static pairing (M2), receipt-gated Server routing, Controller CLI (I05–I07), VehicleSafety and production logical Agent (I-03), B02 conformance, B04 backend regression and HW01 async readiness (PR #22). One-pair real logical E2E and 16-pair mock coverage exist; neither closes spatial/LAN acceptance or observational backpressure. See [existing commands](DEV_WORKFLOW.md#current-baseline-and-commands).
- **Partial:** PR #23 integrated the standalone physics model/SAT fix, model tests and Controller EOF cleanup. Legacy single-vehicle web source is present but unbuilt by standard targets and unconnected to the Agent. There is no `PhysicsBackend`, spatial Agent mode, Controller GUI, supported multi-vehicle map or Demo GUI.
- **Remaining:** B05 spatial and frontends, B06 LAN, B07 evidence/defense preparation, B08 software acceptance. HW02–HW06/ESP32 are deferred. Runtime testing for DOC-01: **NOT RUN**.

## Responsibility register

This is the team's allocation register. The three dimensions below are independent. **PROPOSED** means no reassignment until Dev2 expressly agrees and the owners record approval. **APPROVED** applies to an allocation only after that agreement is recorded here with its scope and effective revision. **SUPERSEDED** proposals have no authority.

| Dimension | Dev1 | Dev2 | Shared |
|---|---|---|---|
| **Implementation — PROPOSED** | Controls Server, Shared Protocol, TCP Transport and core network architecture; optional ESP32 backend/device protocol/firmware, HW02–HW06 deferred. May take a separately authorized package. | Leads B05-A, B05-B (including Agent composition and pose publishing), B05-C1, B05-C2, B05-D and B05-E. Proposed ongoing scope covers Controller, Agent, VehicleSafety, backend interface compatibility and simulator/demo code. | B06–B08, shared boundaries, Makefile/CI, tests and final documentation. |
| **Academic defense — PROPOSED** | Entire relevant Server implementation and architecture: auth, pairing, routing, I/O multiplexing, connection management, buffering, timeouts and resource management. Shared Protocol, TCP Transport and framing. ESP32 Backend, Device Protocol and hardware integration if implemented. | Entire existing and future Controller (including networking and auth) and Vehicle Agent (`AgentNetwork`, `AgentApplication`, `AgentRuntime`); VehicleSafety, VehicleHardwareInterface, backend integration, SimulatedBackend, PhysicsBackend, Physics2DModel, Controller GUI, Map Visualizer, Demo Layer, random input and process coordination. | Understand the overall architecture, common protocol, authentication, control flow, telemetry and connection-loss recovery. |
| **Review and integration — PROPOSED coordination; existing joint approvals still apply** | Coordinates important shared contracts and cross-boundary reviews, integration and acceptance, and leads network evidence and performance verification. | Reviews Controller/Agent/backend/GUI integration, behavior on shared boundaries and corresponding evidence; participates in network-facing review. | Both owners approve frozen changes and coordinate shared API, Makefile/CI, safety/integration tests, final deployment, acceptance and documentation. |

**Current implementation authority until approval:** DIC-1's [ownership boundaries](DEVELOPMENT_INTEGRATION_CONTRACT.md#2-team-ownership-and-repository-boundaries) and existing scoped authorizations still apply. The earlier proposal for Dev1 to lead B05-B and pose publishing is **SUPERSEDED as a proposal**; this does not transfer existing authority. No revised allocation is recorded as APPROVED.

Each academic assignee must be able to explain and modify the entire relevant implementation during defense, including inherited code. An implementation handoff or a separately authorized package never automatically changes academic responsibility or review authority. For physics, graphics and GUI, emphasize actual code and integration. Follow applicable academic disclosure requirements, including for AI assistance; do not imply authorship of inherited work.

Historical Git finding (2026-12-09): `origin/feature/controller-cli` at `bc313c9463ffa6a7d98753e2353bc0b9125409df` was divergent (39 main-only / 3 branch-only commits), with PR #24 reported OPEN/CONFLICTING. Recheck ancestry, PR state and unpublished work before acting. Do not merge stale branches wholesale.

## Decisions before dependent work

All entries below are **pending**. These `R01`–`R06` IDs are decisions, distinct from evidence gates `R1`/`R2`. The [interface decision checklist](B05_IMPLEMENTATION_CONTRACTS.md#approval-deliverables) specifies the repository records required before dependent code. Approval for one package never authorizes the next.

| ID | Required decision and approval |
|---|---|
| R01 | Dev2 confirms reassignment or proposes changes, intended revisions and legacy visualizer usage. Both agree source scope and base (`5de39b4` or identified successor) before implementation. |
| R02 | Both owners approve the GUI-only policy, pipe/status bounds and explicit AUTO, plus actual supported desktop input. Dedicated behavior-only review of Controller Enter/human-input clauses, VCTL v0.4 §§29–30 and related clauses, and DIC-1 alignment before dependent edits; follow originating-spec workflow. Keep CLI and wire/header/API unchanged. |
| R03 | Both accept the local epoch/STOP TX transfer and eventual remote behavior; Dev1 reviews STOP ordering, in-flight frames and watchdog. No remote ACK or instant cross-pair SAFE proof. Required before dependent transfer work/acceptance. |
| R04 | Dev2 proposes the one-slot model adapter and immutable world; Dev1 reviews timing, truthful acceptance/SAFE and failure tests. Both approve world/pose bounds, relevant integration and shared build/test changes. Independent of R02. |
| R05 | Both review world agreement, same-host schema, run directory/trust model and observation isolation before integration. Dev2 is proposed lead for both Agent publisher and map; confirm disposition of legacy web source. No pose in VCTL. |
| R06 | Both approve the software matrix and evidence plan: three-pair graphical LAN demo and separate 16 spatial pairs/32 sessions. Clarify with the instructor any separate hardware commitment, intervehicle collision criteria and academic deliverables. Physical hardware is not a software acceptance gate. |

## Implementation packages

Use separate reviewable scopes. **Parallel after scoped authorization:** A and C1 do not depend on each other. B selector-negative preparation can proceed before A without a dummy physics mode; B core physics needs A but not C/D/E. D can use world/pose fixtures after R04–R05; real display needs B. E arbitration can exercise logical Agents after C2 and policy approval while B/D finish; B05 exit needs the integrated spatial path.

Paths labeled **new** and feature targets below are proposed. These are scope ceilings, not an edit authorization; record one batch, owner, base, approved decisions and exact allowed paths before work. Both owners review shared build/test changes. Every package is done only when its stated evidence and applicable common gates are reviewed; all future feature gates are **NOT RUN**.

Use the [B05 entry map](DEV2_TASKS.md#b05-entry-map) for precise source and authority links. Stop before writes on unexpected changes, unclear scope, unaccepted reassignment, missing prerequisite decisions or contract ambiguity. Coordinate originating protocol changes through [DIC-1 change control](DEVELOPMENT_INTEGRATION_CONTRACT.md#8-change-control-and-when-a-conversation-is-necessary).

### B05-A — PhysicsBackend Adapter

**Lead:** Dev2 (proposed). **Depends on:** R01 and R04. Implement only a bounded world loader and concrete backend reusing `Physics2DModel`, with no GUI, Agent changes or observation I/O. Existing: `src/backends/{physics_2d_model,simulated_backend}.*`, `src/backends/vehicle_hardware_interface.hpp`, `tests/test_physics_2d.cpp`. New: `src/backends/{physics_backend,physics_world}.{hpp,cpp}`, `tests/test_physics_backend.cpp`, `tests/fixtures/world-v1.txt`; joint `test-physics-backend`.

**Evidence / done (P1–P3, R1–R2):** startup unknown → latest `SafeApplied` before `Ready`; exact accepted `{seq,epoch}` and axes including zero, one stage/acceptance per turn, reservation before truth changes. No acceptance on submit, duplicate/older SAFE or retired work cannot activate old targets. Fake-clock 49/50 ms tick, no catch-up, late fault, 249/250/251 ms Agent freshness precedence and same-read CONTROL/STOP/UNSTOP. Prove nonspinning idle, idempotent teardown, honest SAFE, overflow/fault inhibition and restart. Reject oversized, duplicate, nonfinite, invalid world/spawns; test footprint/touching/rotated SAT, world edges, forward/reverse/steering signs, neutral coasting and STOP zero velocity/frozen pose with honest wheel angle. Dev1 reviews the usable concrete constructor/pose accessor and interface compatibility; strict model and adapter tests run.

### B05-B — Agent Physics Integration

**Lead:** Dev2 (proposed), Dev1 integration/safety review. **Depends on:** R01/R04 and A to link physics, R05 for optional pose. Extend `src/vehicle/main.cpp`, `src/vehicle/agent_runtime.{hpp,cpp}` and `tests/test_vehicle_cli.py`; new `src/vehicle/pose_publisher.{hpp,cpp}`, `tests/test_vehicle_physics_real.py`; joint `test-vehicle-physics-real`. Test-only selector prep can check simulated plus physics-only flags, malformed selector and no connection/no secret leak. Add proposed `--backend physics --world PATH [--pose-socket PATH]` to the existing production entrypoint, no Server or VCTL redesign, no change expected in Safety/Application. Retain logical mode.

**Evidence / done (P4, O2, R1–R2):** reject invalid/mismatched options before dialing without leaking PSK; keep real logical and CLI regressions. Run production Controller → Server → physics Agent, correlate accepted control and real pose, stationary SAFE, STOP/loss/watchdog and bounded shutdown. Verify observer absent, stopped, restarted and under pressure without delaying SAFE; identify packet readers as instrumentation.

### B05-C1 — Controller GUI Input Interface

**Lead:** Dev2 (proposed). **Depends on:** R01/R02 (R03 before transfer policy; staged MANUAL/IDLE first). Add proposed machine pipe mode in existing `src/controller/{main.cpp,command.hpp,state_machine.hpp,tx_scheduler.hpp}` as needed; new `src/controller/gui_input.{hpp,cpp}`, `tests/test_controller_gui_pipe.py` and focused Controller fixtures. No second client/session framework. Fix reproduced validation before narrowing.

**Evidence / done (C1, C3, R1):** CLI Enter/default 2000 ms idle, output and EOF compatibility; reject reproduced `set 4294967296 0`, sign/int overflow, fractions/trailing junk, invalid port/idle flags without state or activity change. Check immediate and in-progress connect, wrong RX phase/direction/enum, partial STOP/lifecycle TX, signal/broken stdout, 50 ms cadence without catch-up and 1000 ms UNSTOP deadline from full TX. Exercise 149/150/151 and 1999/2000/2001 ms edges, delayed/stale/wrong-epoch records, incomplete/malformed input, blocked/full/broken pipes, GUI/child exit, no lease renewal at dequeue, coalescing and bounded fd/memory work. Prove explicit STOP precedence and no late OK rearm; review the machine mode against the approved contract.

### B05-C2 — Standalone Controller GUI

**Lead:** Dev2 (proposed). **Depends on:** C1, R02 and a verified desktop. Proposed new `src/controller/gui/{controller_gui,controller_child,x11_keys}.py` (key helper only if X11 selected), `tests/test_controller_gui_input.py`; use existing binaries and logical E2E fixture. One reusable panel, no demo/map dependency.

**Evidence / done (C2, C4, R1):** deterministic policy and actual focused desktop hold >2 s with no synthetic CLI events; release to coast, arrows, both directions, focus loss/lost key-up/stall/suspend, editable/modifier/repeat exclusion, fresh all-up/new press after eligible OK, no held/pre-arm input. One real logical pair standalone; distinguish rejection/auth/OFFLINE/local latch/accepted status, invalidate retired peer/session status. Test `OK + SAFE fault` in one read, historical SAFE before OK and current fault/STOP before new TX. Headless tests do not close the desktop gate.

### B05-D — Multi-vehicle Map

**Lead:** Dev2 (proposed, including B's producer). **Depends on:** R04/R05; fixtures in parallel, B for live observations. New `src/backends/visualizer/{map_server.py,index.html,map.js}`, `tests/test_map_visualizer.py`, joint `test-map-visualizer`; reuse world fixture and drawing in `src/backends/web_assets.hpp`. Review `src/backends/web_visualizer.{hpp,cpp}` and assets with Dev2; resolve or explicitly retire the unbuilt legacy code's strict compilation failure, two-slot reader/writer race risk and detached lifetime. No remote observation/control.

**Evidence / done (O1–O3, R1):** exact world hash/geometry agreement and 1–16 identity slots; reject duplicate/wrong writer, UID, world, malformed/truncated/future/out-of-order data; stale at source age ≥300 ms, unknown distinct, independent Agent/map restart with old incarnation rejected. Test no-reader pressure, missing/reopened socket, HTTP drip/oversize/partial I/O, >4 clients and slow/no readers with bounded resources; show local GET-only observation independent of control/SAFE. Render actual three-Agent pose/heading/velocity with correct orientation, obstacles and no extrapolation. Build/test the supported replacement and demonstrate single-owner lifetime.

### B05-E — Multi-vehicle Demo Layer

**Lead:** Dev2 (proposed), Dev1 safety review. **Depends on:** C2 and approved AUTO/transfer (R02/R03); A/B/D for exit. New `src/controller/gui/demo_gui.py`, `tests/{test_demo_gui,test_demo_spatial_local}.py`, `tests/fixtures/demo-roster-v1.txt` (no secrets); extend C1/C2 driver as needed. Joint `test-demo-gui` and `test-demo-spatial-local`. Reuse panel; one authenticated child per pair, static roster, bounded random source, STOP_ALL and isolated restart.

**Evidence / done (D1–D3, R1):** show sustained drive then select during in-flight UNSTOP/partial control; decoded order or stream closure, both local commits, stalled departure blocks destination, same healthy sessions/seq, rapid switches and no old key/epoch/OK/AUTO carryover. No map/remote ACK gate. Seeded AUTO emits all four intents, no backlog, targeted AUTO off and deliberate enable/arm on a newly nonselected pair. Verify no replay after expiry, collision/fault, disconnect or STOP_ALL; unaffected pairs continue. Finish with three real spatial pairs over localhost, identity/sequence/accepted target/pose evidence, deliberate rearm, neutral/SAFE, wrong-identity rejection, pair isolation and teardown (not LAN evidence).

### B06 — Two-computer Integration

**Lead:** Both; Dev1 leads deployment review, network evidence/performance and failure isolation; Dev2 UI/simulation. **Depends on:** B05 exit, R06, actual authorized A/B environments with supported input/rendering and private credentials. Existing `docs/DEV_WORKFLOW.md`, localhost B05 tests as fixtures; proposed `scripts/dev/run-spatial-demo.sh` if justified, external sanitized logs. Scope is deployment and verification; separately review any fixes.

**Evidence / done (I1–I3):** actual two-host three-pair graphical LAN demo (repeated held-key switches, independent manual/AUTO, static auth, unique spawns and target/pose evidence); physical LAN cut and recovery, Server/one Agent/one Controller/GUI/observer termination and restart, busy/slow reader and collision. Observe SAFE/watchdog and no stale replay, unaffected pair continuity when pair-local. Separate 16 real spatial pairs / 32 simultaneous auth endpoints with per-pair control/receipt/accepted target/pose, targeted STOP/replacement, controlled duration, resources and cleanup. Preserve 16-pair mocks; record topology and observational timing separately.

### B07 — Documentation, Simplification and Defense Preparation

**Lead:** Both; Dev1 docs/gates/network, Dev2 UI/demo. **Depends on:** B06 observations. Existing `README.md`, `docs/DEV_WORKFLOW.md`; proposed demo launcher if useful, joint Makefile/CI feature gate wiring if pending. Only simplify demonstrated friction/duplication in separately scoped changes with regression evidence. Prepare exact commands, scripts, protocol explanations and individual defense materials.

**Evidence / done (S1):** fresh setup from runbook, script syntax/smoke and three-pair rehearsal with manual/AUTO/STOP/fault/restore, clean teardown; strict stable and affected deterministic tests. Clearly label desktop, LAN and observational limits.

### B08 — Software Acceptance

**Lead:** Both; Dev1 evidence coordination. **Depends on:** reviewed B06/B07 evidence and fixes, candidate SHA and R06. Use existing Makefile, CI, B05 tests and B06 procedure; external acceptance package, no new source proposed. Review all gates and exclusions; route defects to scoped fixes/reruns.

**Evidence / done (S2):** both owners sign one reproducible software candidate with three-pair LAN and separate 16-pair spatial qualification and preserved regressions. Record limitations and outstanding academic confirmations. HW02–HW06 deferred and physical demo NOT RUN; no hardware prerequisite or implication of academic completion.

## Common evidence gates

- **R1 (all code changes):** strict Linux build, API check, complete stable regression plus relevant explicit targets/negative tests. Preserve golden wire, wrong PSK/duplicate identity, STOP/receipt ordering, partial streams, bounded TX, pair isolation and 16-pair TCP mocks. Keep observational backpressure separate.
- **R2 (A/B):** B04/logical parity and HW01 required-mode checks; preserve exact issued token even with newer latest, delayed SAFE/NOT_READY and stale replay, pending unknown and truthful retirement/telemetry, oldest unresolved deadlines, session/fence exhaustion and no replay.
- Use the [existing commands](DEV_WORKFLOW.md#current-baseline-and-commands), including actual-main I07B deterministic loop coverage. Each new package documents concrete commands and arguments. Record SHA, flags, binaries/hashes, topology, exact commands/exits, sanitized time/event traces and sequence/identity correlation; mark gaps. No synchronized cross-host clock, guaranteed wire STOP latency or safety claim from screenshots. Label live timings observational.
