# IT4062 Topic 12 — Instructions for AI Coding Agents

This file applies to any AI agent working in this repository. Human contributors must follow the same engineering policy.

**Read `docs/TEAM_ENGINEERING_RULES.md` before modifying any files.** Also inspect the actual current Git state and the relevant authoritative specs; do not use a chat summary as the source of truth.

## Documentation map and current code entrypoints

- Start with `README.md` for the current implementation inventory, Mermaid architecture, directory layout and documentation index; use `docs/DEV_WORKFLOW.md` and the actual `Makefile` / `.github/workflows/ci.yml` for build/test commands.
- Read `docs/PROTOCOL_SPEC_v0.4.md` for wire/lifecycle authority, `docs/SHARED_API_CONTRACT.md` plus `include/vctl/*.hpp` for the shared C++ API, and the relevant `docs/SERVER_SPEC.md` / `docs/CONTROLLER_SPEC.md` before module work. `docs/DEVELOPMENT_INTEGRATION_CONTRACT.md` defines ownership and integration conventions. README and evidence notes do not override these contracts.
- Some contracts retain pre-M1/pre-code wording and reserved future commands. Inspect current source and targets for implementation status; do not silently resolve contract discrepancies or edit frozen contracts as onboarding cleanup.
- Server entrypoints are `src/server/runtime/{main,auth_listener,routing_listener}.cpp`; auth/credentials live in `src/server/auth/`, registry in `src/server/pairing/`, validation/gating in `src/server/control/`. Shared codec/transport is in `src/common/`.
- For current Server-only TCP demos, read `docs/M3_ROUTING_DEMO.md` and `docs/M3_SERVER_MOCK_DEMO.md`. For observational stress limits, read `docs/M4_BACKPRESSURE_EVIDENCE.md`. `docs/M3_VEHICLE_SAFETY_CORE.md` describes the standalone safety core, not an integrated Agent/backend. Controller CLI, Vehicle Agent TCP runtime, simulator and hardware are not supplied by the Python mocks.
- Reuse these existing documents; do not create competing onboarding guides or duplicate wire/API definitions. The originating protocol and official milestone roadmap remain in the separate Project Workspace repository.

## Non-negotiable constraints

- **Do not change** VCTL wire encoding, message IDs/sizes, `include/vctl/*.hpp`, or shared protocol/API contracts without *explicit agreement from both team members* and a reviewed dedicated change.
- Owner A: `src/server/`, `src/vehicle/`, physical backend, and core transport. Owner B: `src/controller/` and simulated backend/visualizer. Shared headers, `Makefile`, shared tests, and integration require coordination.
- Treat valid STOP, receipt ordering, generation/identity ownership, bounded queues and the VehicleSafety SAFE state as safety invariants. Never weaken them to make a test pass.
- **Do not** commit, push, merge, force-reset, delete unknown files, install packages, or modify another owner's code without explicit authorization.
- Do not claim PASS without the exact command, exit status, and runtime evidence. Clearly label `NOT TESTED` and separate mock TCP clients from real vehicle or hardware tests.
- Avoid committed secrets, PSKs, API keys, credentials and private logs. Preserve the existing test framework and reproducible tests.

## Per-task workflow

1. `pwd; git branch --show-current; git status --short; git log -1 --oneline`.
2. Read the authorized task, `docs/TEAM_ENGINEERING_RULES.md`, and relevant specs/tests.
3. Stop and ask for owner review if scope, dirty files, API changes or contract ambiguity are discovered.
4. Change only authorized files; write regression and negative tests; run relevant tests plus the stable project regression command.
5. Handoff: changed paths, base SHA, actual test commands and exit codes, residual risks, and diff including untracked files. No commits without owner approval.

## Language and output

- Communicate with AI agents and write technical task/handoff notes in **English**.
- Preserve existing Vietnamese comments and project documentation. Write Vietnamese academic reports when requested.
- Keep terminal stdout concise; store full failure output in a log.
