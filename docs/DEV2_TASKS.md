# Dev2 — start here

**Current requested work:** See [DEV2-FINAL-01](DEV2_FINAL_01.md) for the active correction package targeting the reviewed PR #26 candidate and endpoint/simulation completion. The sections below record the historical `5de39b4` (PR #23) baseline guide and B05 roadmap plan; existing approved contracts remain authoritative, and pending decisions remain unapproved until explicitly agreed by both owners.

The reviewed production baseline is `5de39b45de5c911c2ebb2b9e14e7494a105005c1` (PR #23). The Server, Controller CLI and logical Agent already work through production entrypoints; the physics model is separate, and there is no supported GUI or integrated map. The objective is a reusable standalone control panel and a real two-computer spatial demo, starting with three pairs and retaining the separate 16-pair qualification.

## Confirm before touching source

You are a separate developer using your own authorized checkout, account, host and tools. Identify your current branch, base, intended published changes, unpublished work and legacy visualizer users. Agree a baseline with Dev1; preserve local work and synchronize safely on a dedicated branch. Verify the current disposition and ancestry of the historically stale `feature/controller-cli` / PR #24 before proposing anything from it. Do not merge stale branches wholesale.

Explicitly accept or revise the [responsibility register](DEVELOPMENT_ROADMAP.md#responsibility-register): implementation, academic defense, and review and integration are separate. In particular confirm Agent composition, pose publishing, VehicleSafety and backend compatibility. Agree one package, its base, allowed paths and applicable approvals before editing. This guide grants no implementation authorization.

## Reading order

1. [README](../README.md) and [project architecture](PROJECT_ARCHITECTURE.md): current components and target.
2. [Demo specification](DEMO_SPEC.md) and [roadmap](DEVELOPMENT_ROADMAP.md): demo behavior, ownership, package scope, paths, dependencies and per-package definition of done.
3. [B05 implementation contracts](B05_IMPLEMENTATION_CONTRACTS.md): proposed details, including what needs approval.
4. For B05-A read the [backend contract](HARDWARE_BACKEND_CONTRACT.md), [HW01 semantics](HW01_ASYNC_CANDIDATE.md), [Agent spec](VEHICLE_AGENT_SPEC.md) and [existing backend headers](../src/backends/). For Controller work read the [Controller spec](CONTROLLER_SPEC.md). Follow [VCTL](PROTOCOL_SPEC_v0.4.md) and the [Shared API](SHARED_API_CONTRACT.md) across both.
5. [Development workflow](DEV_WORKFLOW.md), [integration contract](DEVELOPMENT_INTEGRATION_CONTRACT.md) and [team rules](TEAM_ENGINEERING_RULES.md): commands, approved boundaries, PRs and evidence.

## First batch and later work

Start with **[B05-A](DEVELOPMENT_ROADMAP.md#b05-a--physicsbackend-adapter)** after ownership, source scope and adapter/world approval. Build a concrete `PhysicsBackend` and bounded world loader reusing `Physics2DModel`. Leave logical `SimulatedBackend`, VehicleHardwareInterface, HW01 and Agent composition intact. Done when P1–P3 and the shared build/regression and HW01/B04 gates have reproducible evidence and Dev1 can review the concrete composition boundary.

| Next package | Dependency and exit |
|---|---|
| [B05-B](DEVELOPMENT_ROADMAP.md#b05-b--agent-physics-integration) | A for real selection; R05 for pose. P4/O2 and preserved logical behavior show real spatial control and SAFE independent of observation. |
| [B05-C1](DEVELOPMENT_ROADMAP.md#b05-c1--controller-gui-input-interface) | Parallel to A/B after R02; close C1/C3 with CLI parity and bounded machine input/output. |
| [B05-C2](DEVELOPMENT_ROADMAP.md#b05-c2--standalone-controller-gui) | C1 and verified desktop. Close C2/C4 on the actual desktop and a live logical pair. |
| [B05-D](DEVELOPMENT_ROADMAP.md#b05-d--multi-vehicle-map) | Start with fixtures after world/pose approval; B for live pose. Close O1–O3 and resolve or retire legacy visualizer hazards. |
| [B05-E](DEVELOPMENT_ROADMAP.md#b05-e--multi-vehicle-demo-layer) | C2 and AUTO/transfer approval. Close D1–D3 including A/B/D for the three production spatial pairs locally. |
| [B06–B08](DEVELOPMENT_ROADMAP.md#b06--two-computer-integration) | Joint LAN integration, rehearsal/runbook and both-owner software acceptance, with separate 16-pair qualification. |

## Working agreement and evidence

- Use a dedicated branch for each authorized scope, coordinate shared files (including Makefile, CI, shared tests and docs), and have the other owner review cross-boundary changes. Frozen changes require explicit approval from both owners and dedicated review; no silent VCTL, shared API, backend API or operator-idle change.
- Preserve STOP precedence, receipt and partial-frame ordering, freshness/watchdog, generations/identity ownership, bounded queues, fault behavior and SAFE. Keep direct functions, concrete structs/classes and existing boundaries; do not build factories, plugin registries, event buses, extra workers or processes without a concrete requirement. See [engineering rules](TEAM_ENGINEERING_RULES.md#8-simplicity-and-understanding).
- For each implementation PR supply base/head SHA, build flags, commands and exit codes, production vs fixture endpoints, sanitized runtime traces, gate IDs and `NOT RUN` gaps. Run strict Linux build/API checks, complete stable regression and the package's targeted positive and negative cases. Preserve partial I/O, wrong auth, pair isolation and bounded resources. Never use headless or mock tests as proof of desktop or deployment behavior.
- Know the entire code assigned to you for [academic defense](DEVELOPMENT_ROADMAP.md#responsibility-register), including inherited code; preserve required academic disclosures.

## B05 entry map

For every row, the roadmap package linked above supplies the allowed scope, dependencies, negative tests and exit gate. Apply [common evidence gates](DEVELOPMENT_ROADMAP.md#common-evidence-gates) and [approval deliverables](B05_IMPLEMENTATION_CONTRACTS.md#approval-deliverables). Proposed files in the roadmap are not present at the baseline.

| Batch | Existing code and authority to read | Proposed behavior to review |
|---|---|---|
| A | [`Physics2DModel`](../src/backends/physics_2d_model.hpp), [`VehicleHardwareInterface`](../src/backends/vehicle_hardware_interface.hpp), [`SimulatedBackend`](../src/backends/simulated_backend.hpp), [backend contract](HARDWARE_BACKEND_CONTRACT.md), [HW01](HW01_ASYNC_CANDIDATE.md) | [Adapter/composition](B05_IMPLEMENTATION_CONTRACTS.md#physics-and-agent-composition--r04) and [world](B05_IMPLEMENTATION_CONTRACTS.md#world-file--r04); R04 before dependent code. |
| B | [Agent entry point](../src/vehicle/main.cpp), [`AgentRuntime`](../src/vehicle/agent_runtime.hpp), [`AgentApplication`](../src/vehicle/agent_application.hpp), [Agent spec](VEHICLE_AGENT_SPEC.md), backend contract and HW01 above | [Selection and ownership](B05_IMPLEMENTATION_CONTRACTS.md#physics-and-agent-composition--r04); optional [pose](B05_IMPLEMENTATION_CONTRACTS.md#local-observation--r05) only after R05. |
| C1 | [Controller main](../src/controller/main.cpp), [command parser](../src/controller/command.hpp), [`ControllerStateMachine`](../src/controller/state_machine.hpp), [`ControllerTx`](../src/controller/tx_scheduler.hpp), [Controller spec](CONTROLLER_SPEC.md#5-operator-input-and-command-sequencing), [VCTL](PROTOCOL_SPEC_v0.4.md) | [Pipe and STATUS](B05_IMPLEMENTATION_CONTRACTS.md#pipe-records-and-resource-bounds), [leases and arm](B05_IMPLEMENTATION_CONTRACTS.md#keyboard-leases-and-arm); R02 before machine behavior. |
| C2 | Same Controller and authority as C1; approved C1 interface and [logical E2E fixture](../tests/test_controller_i06b_e2e.py) | [Panel and keyboard](B05_IMPLEMENTATION_CONTRACTS.md#controller-and-panel--r02), [demo operator behavior](DEMO_SPEC.md#operator-behavior); actual supported desktop required. |
| D | [Legacy observer](../src/backends/web_visualizer.cpp), [drawing assets](../src/backends/web_assets.hpp), [`Physics2DModel`](../src/backends/physics_2d_model.hpp), approved B publisher for live tests | [World](B05_IMPLEMENTATION_CONTRACTS.md#world-file--r04) and [read-only POSE1/map](B05_IMPLEMENTATION_CONTRACTS.md#local-observation--r05); shared fixture agreement first. |
| E | [Controller TX](../src/controller/tx_scheduler.hpp), [Controller spec](CONTROLLER_SPEC.md#6-periodic-control-and-tx-ordering), approved C1/C2 driver and panel; [Agent spec](VEHICLE_AGENT_SPEC.md) for SAFE boundary | [Roster/pipe](B05_IMPLEMENTATION_CONTRACTS.md#controller-and-panel--r02) and [transfer/AUTO](B05_IMPLEMENTATION_CONTRACTS.md#transfer-and-bounded-auto--r02r03); R02/R03 before dependent work. |

## AI Coding Assistant — Starter Prompt

```text
Work in my authorized checkout of this shared repository. Do not assume an
account, host, path, tool provider, or access to material outside the repository.

Read AGENTS.md, docs/TEAM_ENGINEERING_RULES.md, docs/DEV2_TASKS.md,
docs/PROJECT_ARCHITECTURE.md, docs/DEVELOPMENT_ROADMAP.md, the relevant
implementation contracts and real source and tests. Inspect the current branch,
HEAD/base, working tree (including staged and untracked paths) and actual
implementation status. Historical notes do not authorize changes.

Identify exactly one explicitly authorized package, its owner, base, goal,
dependencies, recorded approvals and allowed files. If no package is authorized,
report the proposed next batch and its blockers without editing source. Stop
before writes if ownership or scope is unclear, the checkout has unexpected
changes, a prerequisite decision is unapproved or the contracts disagree.
Preserve existing uncommitted work and other owners' modules. Request explicit
owner coordination for unapproved technical decisions, shared and frozen
contracts and any originating-protocol amendment. Do not resolve uncertainty by
inventing a spec, expanding the task, or treating a proposal as approval.

Implement only the authorized batch. Use the simplest sufficient solution and
reuse existing code and interfaces. Preserve framing, authentication, STOP/SAFE,
watchdog, ordering, bounded resources and applicable tests. Avoid speculative
abstractions, extra services and unrelated redesigns. Do not disguise AI use.

Run the required checks and collect reproducible, sanitized evidence. Report
changed files (including new files), base/head, exact commands and exit codes,
contract implications, limitations, untested cases and remaining risks. Keep
credentials and private material out of the diff and shared evidence. Do not
commit, push, merge or discard work without authorization.

Stop after this batch and hand off its results. Do not automatically implement
the next roadmap package, even if it is ready.
```
